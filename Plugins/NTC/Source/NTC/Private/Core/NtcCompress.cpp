#include "NtcCompress.h"

#if NTC_WITH_LIBNTC

#pragma push_macro("NTC_API")
#undef NTC_API
#include <libntc/ntc.h>
#pragma pop_macro("NTC_API")

#include <algorithm>
#include <mutex>

namespace
{

std::mutex GCudaMutex;

ntc::BlockCompressedFormat BcFromInt(const int Value)
{
	switch (Value)
	{
	case 1: return ntc::BlockCompressedFormat::BC1;
	case 4: return ntc::BlockCompressedFormat::BC4;
	case 5: return ntc::BlockCompressedFormat::BC5;
	case 7: return ntc::BlockCompressedFormat::BC7;
	default: return ntc::BlockCompressedFormat::None;
	}
}

int MipCountFor(int Width, int Height)
{
	int Mips = 1;
	while (Width > 1 || Height > 1)
	{
		Width = std::max(1, Width / 2);
		Height = std::max(1, Height / 2);
		++Mips;
	}
	return Mips;
}

} // namespace

bool ntc_cuda_available(std::string& OutError)
{
	std::lock_guard<std::mutex> Lock(GCudaMutex);
	ntc::ContextParameters Params;
	Params.cudaDevice = 0;
	Params.graphicsApi = ntc::GraphicsAPI::None;
	Params.enableCooperativeVector = false;

	ntc::IContext* Context = nullptr;
	const ntc::Status Status = ntc::CreateContext(&Context, Params);
	if (Context)
	{
		ntc::DestroyContext(Context);
	}
	if (Status == ntc::Status::Ok)
	{
		OutError.clear();
		return true;
	}
	OutError = std::string("CreateContext: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
	return false;
}

bool ntc_compress_texture_set(const NtcCompressRequest& Request, const std::atomic<bool>* Cancel, NtcCompressProgress* Progress, float* OutActualBpp, std::string& OutError)
{
	if (Request.textures.empty())
	{
		OutError = "No textures to compress.";
		return false;
	}
	if (Request.width <= 0 || Request.height <= 0)
	{
		OutError = "Invalid texture set size.";
		return false;
	}
	if (Request.output_path.empty())
	{
		OutError = "Missing output path.";
		return false;
	}

	int TotalChannels = 0;
	for (const NtcCompressChannel& Channel : Request.textures)
	{
		TotalChannels += Channel.num_channels;
	}
	if (TotalChannels <= 0 || TotalChannels > NTC_MAX_CHANNELS)
	{
		OutError = "Channel count must be 1..16, got " + std::to_string(TotalChannels);
		return false;
	}

	std::lock_guard<std::mutex> Lock(GCudaMutex);

	auto Log = [&](const char* Message)
	{
		if (Request.on_log)
		{
			NtcCompressProgress Snap;
			if (Progress)
			{
				Snap = *Progress;
			}
			Request.on_log(Snap, Message);
		}
	};

	Log("Creating CUDA context");

	ntc::ContextParameters Params;
	Params.cudaDevice = 0;
	Params.graphicsApi = ntc::GraphicsAPI::None;
	Params.enableCooperativeVector = false;

	ntc::IContext* Context = nullptr;
	ntc::Status Status = ntc::CreateContext(&Context, Params);
	if (Status != ntc::Status::Ok || !Context)
	{
		OutError = std::string("CUDA CreateContext failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		if (Context)
		{
			ntc::DestroyContext(Context);
		}
		return false;
	}

	const int FullChain = MipCountFor(Request.width, Request.height);
	int Mips = Request.mips > 0 ? Request.mips : FullChain;
	if (Mips < 1)
	{
		Mips = 1;
	}
	if (Mips > NTC_MAX_MIPS)
	{
		Mips = NTC_MAX_MIPS;
	}

	ntc::TextureSetDesc Desc;
	Desc.width = Request.width;
	Desc.height = Request.height;
	Desc.channels = TotalChannels;
	Desc.mips = Mips;

	ntc::TextureSetFeatures Features;
	Features.stagingBytesPerPixel = 4;
	Features.enableCompression = true;

	ntc::ITextureSet* TextureSet = nullptr;
	Status = Context->CreateTextureSet(Desc, Features, &TextureSet);
	if (Status != ntc::Status::Ok || !TextureSet)
	{
		OutError = std::string("CreateTextureSet failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		ntc::DestroyContext(Context);
		return false;
	}

	auto Cleanup = [&]()
	{
		if (TextureSet)
		{
			Context->DestroyTextureSet(TextureSet);
			TextureSet = nullptr;
		}
		if (Context)
		{
			ntc::DestroyContext(Context);
			Context = nullptr;
		}
	};

	float ActualBpp = 0.f;
	ntc::LatentShape Shape;
	Status = ntc::PickLatentShape(Request.bits_per_pixel, ActualBpp, Shape);
	if (OutActualBpp)
	{
		*OutActualBpp = ActualBpp;
	}
	if (Status != ntc::Status::Ok)
	{
		OutError = std::string("PickLatentShape failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		Cleanup();
		return false;
	}
	Status = TextureSet->SetLatentShape(Shape);
	if (Status != ntc::Status::Ok)
	{
		OutError = std::string("SetLatentShape failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		Cleanup();
		return false;
	}

	int FirstChannel = 0;
	for (const NtcCompressChannel& Channel : Request.textures)
	{
		ntc::ITextureMetadata* Meta = TextureSet->AddTexture();
		if (!Meta)
		{
			OutError = "AddTexture failed.";
			Cleanup();
			return false;
		}
		Meta->SetName(Channel.name.c_str());
		Status = Meta->SetChannels(FirstChannel, Channel.num_channels);
		if (Status != ntc::Status::Ok)
		{
			OutError = std::string("SetChannels failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
			Cleanup();
			return false;
		}
		Meta->SetChannelFormat(ntc::ChannelFormat::UNORM8);
		Meta->SetBlockCompressedFormat(BcFromInt(Channel.bc_format));
		Meta->SetRgbColorSpace(Channel.srgb ? ntc::ColorSpace::sRGB : ntc::ColorSpace::Linear);
		Meta->SetAlphaColorSpace(ntc::ColorSpace::Linear);

		ntc::ColorSpace Spaces[4];
		for (int ChannelIndex = 0; ChannelIndex < 4; ++ChannelIndex)
		{
			Spaces[ChannelIndex] = (Channel.srgb && ChannelIndex < 3) ? ntc::ColorSpace::sRGB : ntc::ColorSpace::Linear;
		}

		const int WrittenMips = std::min(Mips, static_cast<int>(Channel.mip_rgba8.size()));
		if (WrittenMips < 1)
		{
			OutError = "Texture " + Channel.name + " has no mip data.";
			Cleanup();
			return false;
		}
		for (int Mip = 0; Mip < WrittenMips; ++Mip)
		{
			const int MipWidth = std::max(1, Request.width >> Mip);
			const int MipHeight = std::max(1, Request.height >> Mip);
			const size_t Expected = static_cast<size_t>(MipWidth) * static_cast<size_t>(MipHeight) * 4;
			if (Channel.mip_rgba8[Mip].size() < Expected)
			{
				OutError = "Texture " + Channel.name + " mip " + std::to_string(Mip) + " is truncated.";
				Cleanup();
				return false;
			}
			ntc::WriteChannelsParameters Write;
			Write.mipLevel = Mip;
			Write.firstChannel = FirstChannel;
			Write.numChannels = Channel.num_channels;
			Write.pData = Channel.mip_rgba8[Mip].data();
			Write.addressSpace = ntc::AddressSpace::Host;
			Write.width = MipWidth;
			Write.height = MipHeight;
			Write.pixelStride = 4;
			Write.rowPitch = static_cast<size_t>(MipWidth) * 4;
			Write.channelFormat = ntc::ChannelFormat::UNORM8;
			Write.srcColorSpaces = Spaces;
			Write.dstColorSpaces = Spaces;
			Status = TextureSet->WriteChannels(Write);
			if (Status != ntc::Status::Ok)
			{
				OutError = std::string("WriteChannels(") + Channel.name + " mip " + std::to_string(Mip) + ") failed: " + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
				Cleanup();
				return false;
			}
		}
		FirstChannel += Channel.num_channels;
	}

	bool bNeedGenerate = false;
	for (const NtcCompressChannel& Channel : Request.textures)
	{
		if (static_cast<int>(Channel.mip_rgba8.size()) < Mips)
		{
			bNeedGenerate = true;
			break;
		}
	}
	if (bNeedGenerate && Mips > 1)
	{
		Status = TextureSet->GenerateMips();
		if (Status != ntc::Status::Ok)
		{
			OutError = std::string("GenerateMips failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
			Cleanup();
			return false;
		}
	}

	ntc::CompressionSettings Settings;
	Settings.trainingSteps = std::max(1000, Request.training_steps);
	// 100 步一切，是为了躲开 Windows TDR。一次把 4K 训完会被驱动重置。
	Settings.stepsPerIteration = 100;
	Status = TextureSet->BeginCompression(Settings);
	if (Status != ntc::Status::Ok)
	{
		OutError = std::string("BeginCompression failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		Cleanup();
		return false;
	}

	ntc::CompressionStats Stats;
	do
	{
		if (Cancel && Cancel->load())
		{
			TextureSet->AbortCompression();
			OutError = "Compression cancelled.";
			Cleanup();
			return false;
		}
		Status = TextureSet->RunCompressionSteps(&Stats);
		if (Progress)
		{
			Progress->step = Stats.currentStep;
			Progress->total = Settings.trainingSteps;
			Progress->loss = Stats.loss;
		}
		Log("Training");
		if (Status != ntc::Status::Incomplete && Status != ntc::Status::Ok)
		{
			OutError = std::string("RunCompressionSteps failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
			Cleanup();
			return false;
		}
	} while (Status == ntc::Status::Incomplete);

	Status = TextureSet->FinalizeCompression();
	if (Status != ntc::Status::Ok)
	{
		OutError = std::string("FinalizeCompression failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		Cleanup();
		return false;
	}

	Status = TextureSet->SaveToFile(Request.output_path.c_str());
	if (Status != ntc::Status::Ok)
	{
		OutError = std::string("SaveToFile failed: ") + ntc::StatusToString(Status) + " " + ntc::GetLastErrorMessage();
		Cleanup();
		return false;
	}

	Cleanup();
	OutError.clear();
	return true;
}

#else

bool ntc_cuda_available(std::string& OutError)
{
	OutError = "LibNTC SDK is not in Plugins/NTC/ThirdParty/LibNTC.";
	return false;
}

bool ntc_compress_texture_set(const NtcCompressRequest&, const std::atomic<bool>*, NtcCompressProgress*, float* OutActualBpp, std::string& OutError)
{
	if (OutActualBpp)
	{
		*OutActualBpp = 0.f;
	}
	OutError = "LibNTC SDK is not in Plugins/NTC/ThirdParty/LibNTC.";
	return false;
}

#endif
