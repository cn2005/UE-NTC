// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTPayloadLoader.h"

#include "NTCVTProducerModule.h"

#if !NTC_WITH_LIBNTC

bool NTCVTLoadPayloadForGPU(const TArray<uint8>&, FNTCVTParsedPayload&, FString& OutError, int32)
{
	OutError = TEXT("LibNTC SDK is not configured (NTC_WITH_LIBNTC=0).");
	return false;
}

bool NTCVTDecompressLatentMip(const TArray<uint8>&, int32, TArray<FNTCVTLatentSlice>&, FString& OutError)
{
	OutError = TEXT("LibNTC SDK is not configured (NTC_WITH_LIBNTC=0).");
	return false;
}

#else

#pragma push_macro("NTC_API")
#undef NTC_API
#include <libntc/ntc.h>
#pragma pop_macro("NTC_API")

#include <cstring>

namespace
{
struct FNtcReadScope
{
	ntc::IContext* Context = nullptr;
	ntc::IStream* Stream = nullptr;
	ntc::ITextureSetMetadata* Meta = nullptr;

	~FNtcReadScope()
	{
		if (Context && Meta)
		{
			Context->DestroyTextureSetMetadata(Meta);
		}
		if (Context && Stream)
		{
			Context->CloseMemory(Stream);
		}
		if (Context)
		{
			ntc::DestroyContext(Context);
		}
	}
};

bool OpenCpuMetadataScope(const TArray<uint8>& PayloadBytes, FNtcReadScope& OutScope, FString& OutError)
{
	if (PayloadBytes.Num() == 0)
	{
		OutError = TEXT(".ntc payload is empty.");
		return false;
	}

	// 严格遵守 A-M6：仅创建 CPU-only IContext（无独立 D3D12 设备、无 CUDA）。
	ntc::ContextParameters Params;
	Params.cudaDevice = ntc::DisableCudaDevice;
	Params.graphicsApi = ntc::GraphicsAPI::None;
	Params.enableCooperativeVector = false;

	ntc::Status Status = ntc::CreateContext(&OutScope.Context, Params);
	// LibNTC v0.10.1-beta 在 DisableCudaDevice 时会成功创建 Context 并返回 Status::CudaUnavailable。
	if (!OutScope.Context || (Status != ntc::Status::Ok && Status != ntc::Status::CudaUnavailable))
	{
		OutError = FString::Printf(
			TEXT("ntc::CreateContext (CPU-only) failed (%s): %s"),
			UTF8_TO_TCHAR(ntc::StatusToString(Status)),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}

	Status = OutScope.Context->OpenReadOnlyMemory(
		PayloadBytes.GetData(),
		static_cast<size_t>(PayloadBytes.Num()),
		&OutScope.Stream);
	if (Status != ntc::Status::Ok || !OutScope.Stream)
	{
		OutError = FString::Printf(
			TEXT("OpenReadOnlyMemory failed: %s"),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}

	Status = OutScope.Context->CreateTextureSetMetadataFromStream(OutScope.Stream, &OutScope.Meta);
	if (Status != ntc::Status::Ok || !OutScope.Meta)
	{
		OutError = FString::Printf(
			TEXT("CreateTextureSetMetadataFromStream failed: %s"),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}

	return true;
}

bool ReadAndDecompressLatent(
	ntc::IStream* Stream,
	const ntc::BufferFootprint& Range,
	ntc::IContext* Context,
	TArray<uint8>& OutBytes,
	FString& OutError)
{
	if (Range.rangeInStream.size == 0)
	{
		OutError = TEXT("Latent buffer range is empty.");
		return false;
	}
	if (!Stream->Seek(Range.rangeInStream.offset))
	{
		OutError = TEXT("Failed to seek .ntc stream to latent slice.");
		return false;
	}

	TArray<uint8> Stored;
	Stored.SetNumUninitialized(static_cast<int32>(Range.rangeInStream.size));
	if (!Stream->Read(Stored.GetData(), Range.rangeInStream.size))
	{
		OutError = TEXT("Failed to read latent slice from .ntc stream.");
		return false;
	}

	if (Range.compressionType == ntc::CompressionType::None)
	{
		OutBytes = MoveTemp(Stored);
		return true;
	}

	const uint64 UncompressedSize = Range.uncompressedSize > 0 ? Range.uncompressedSize : Range.rangeInStream.size;
	OutBytes.SetNumUninitialized(static_cast<int32>(UncompressedSize));
	const ntc::Status Status = Context->DecompressBuffer(
		Range.compressionType,
		Stored.GetData(),
		static_cast<size_t>(Stored.Num()),
		OutBytes.GetData(),
		static_cast<size_t>(OutBytes.Num()),
		Range.uncompressedCrc32);
	if (Status != ntc::Status::Ok)
	{
		OutError = FString::Printf(
			TEXT("DecompressBuffer failed (%s): %s"),
			UTF8_TO_TCHAR(ntc::StatusToString(Status)),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}
	return true;
}

bool DecompressSingleLatentMip(
	FNtcReadScope& Scope,
	int32 Mip,
	int32 ArraySize,
	TArray<FNTCVTLatentSlice>& InOutSlices,
	FString& OutError)
{
	for (int32 Layer = 0; Layer < ArraySize; ++Layer)
	{
		ntc::LatentTextureFootprint Footprint{};
		if (Scope.Meta->GetLatentTextureFootprint(Mip, Layer, Footprint) != ntc::Status::Ok)
		{
			continue;
		}
		FNTCVTLatentSlice Slice;
		Slice.MipLevel = Mip;
		Slice.ArrayLayer = Layer;
		Slice.Width = Footprint.width;
		Slice.Height = Footprint.height;
		Slice.RowPitch = Footprint.rowPitch > 0 ? static_cast<int32>(Footprint.rowPitch) : (Footprint.width * 2);
		if (!ReadAndDecompressLatent(Scope.Stream, Footprint.buffer, Scope.Context, Slice.Bytes, OutError))
		{
			return false;
		}
		InOutSlices.Add(MoveTemp(Slice));
	}
	return true;
}
} // namespace

bool NTCVTLoadPayloadForGPU(
	const TArray<uint8>& PayloadBytes,
	FNTCVTParsedPayload& OutPayload,
	FString& OutError,
	int32 MaxCoarseMipsToDecompress)
{
	FNtcReadScope Scope;
	if (!OpenCpuMetadataScope(PayloadBytes, Scope, OutError))
	{
		return false;
	}

	const ntc::TextureSetDesc& Desc = Scope.Meta->GetDesc();
	OutPayload.ImageWidth = Desc.width;
	OutPayload.ImageHeight = Desc.height;
	OutPayload.ImageMips = Desc.mips;

	// 固定走 GenericInt8（DP4a，所有 SM 6.4+ 独显通用）。
	const ntc::InferenceWeightType WeightType = ntc::InferenceWeightType::GenericInt8;
	if (!Scope.Meta->IsInferenceWeightTypeSupported(WeightType))
	{
		OutError = TEXT(".ntc payload does not contain GenericInt8 inference weights.");
		return false;
	}

	const void* WeightData = nullptr;
	size_t WeightUploadSize = 0;
	size_t WeightConvertedSize = 0;
	ntc::Status Status = Scope.Meta->GetInferenceWeights(WeightType, &WeightData, &WeightUploadSize, &WeightConvertedSize);
	if (Status != ntc::Status::Ok || !WeightData || WeightUploadSize == 0)
	{
		OutError = FString::Printf(
			TEXT("GetInferenceWeights failed: %s"),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}

	// ByteAddressBuffer 要求 4 字节对齐；同时预留至少 16 字节防止越界读。
	const size_t AlignedWeightSize = Align(WeightUploadSize, 16);
	OutPayload.WeightsBytes.SetNumZeroed(static_cast<int32>(AlignedWeightSize));
	FMemory::Memcpy(OutPayload.WeightsBytes.GetData(), WeightData, WeightUploadSize);

	ntc::InferenceData InferenceData{};
	Status = Scope.Context->MakeInferenceData(Scope.Meta, WeightType, /*firstLatentMipInTexture=*/0, &InferenceData);
	if (Status != ntc::Status::Ok)
	{
		OutError = FString::Printf(
			TEXT("MakeInferenceData failed: %s"),
			UTF8_TO_TCHAR(ntc::GetLastErrorMessage()));
		return false;
	}

	const NtcTextureSetConstants& C = InferenceData.constants;
	for (int32 Mip = 0; Mip < NTC_MAX_MIPS; ++Mip)
	{
		int32 PosLodBits = 0;
		int32 PosScaleBits = 0;
		std::memcpy(&PosLodBits, &C.colorMips[Mip].positionLod, sizeof(int32));
		std::memcpy(&PosScaleBits, &C.colorMips[Mip].positionScale, sizeof(int32));
		OutPayload.Constants.ColorMips[Mip] = FIntVector4(
			C.colorMips[Mip].neuralMip,
			PosLodBits,
			PosScaleBits,
			C.colorMips[Mip].pad);
	}
	OutPayload.Constants.NetworkWeightOffsets = FIntVector4(
		C.networkWeightOffsets[0], C.networkWeightOffsets[1], C.networkWeightOffsets[2], C.networkWeightOffsets[3]);
	OutPayload.Constants.NetworkBiasOffsets = FIntVector4(
		C.networkBiasOffsets[0], C.networkBiasOffsets[1], C.networkBiasOffsets[2], C.networkBiasOffsets[3]);
	OutPayload.Constants.NetworkScaleOffsets = FIntVector4(
		C.networkScaleOffsets[0], C.networkScaleOffsets[1], C.networkScaleOffsets[2], C.networkScaleOffsets[3]);
	OutPayload.Constants.ImageWidth = C.imageWidth;
	OutPayload.Constants.ImageHeight = C.imageHeight;
	OutPayload.Constants.ImageMips = C.imageMips;
	OutPayload.Constants.ValidChannelMask = C.validChannelMask;
	OutPayload.Constants.ChannelColorSpaces = C.channelColorSpaces;

	const int32 TextureCount = Scope.Meta->GetTextureCount();
	OutPayload.Slots.Reserve(TextureCount);
	for (int32 Index = 0; Index < TextureCount; ++Index)
	{
		const ntc::ITextureMetadata* TexMeta = Scope.Meta->GetTexture(Index);
		FNTCVTTextureSlotMeta Slot;
		Slot.Name = (TexMeta && TexMeta->GetName() && TexMeta->GetName()[0])
			? UTF8_TO_TCHAR(TexMeta->GetName())
			: FString::Printf(TEXT("texture_%d"), Index);
		Slot.FirstChannel = TexMeta ? TexMeta->GetFirstChannel() : 0;
		Slot.NumChannels = TexMeta ? TexMeta->GetNumChannels() : 0;
		Slot.bSRGB = TexMeta && TexMeta->GetRgbColorSpace() == ntc::ColorSpace::sRGB;
		OutPayload.Slots.Add(MoveTemp(Slot));
	}

	const ntc::LatentTextureDesc LatentDesc = Scope.Meta->GetLatentTextureDesc();
	OutPayload.LatentWidth = LatentDesc.width;
	OutPayload.LatentHeight = LatentDesc.height;
	OutPayload.LatentMipLevels = LatentDesc.mipLevels;
	OutPayload.LatentArraySize = LatentDesc.arraySize;

	const int32 StartMip = (MaxCoarseMipsToDecompress > 0 && LatentDesc.mipLevels > MaxCoarseMipsToDecompress)
		? (LatentDesc.mipLevels - MaxCoarseMipsToDecompress)
		: 0;
	OutPayload.InitialResidentStartMip = StartMip;
	OutPayload.LatentSlices.Reserve((LatentDesc.mipLevels - StartMip) * LatentDesc.arraySize);

	for (int32 Mip = StartMip; Mip < LatentDesc.mipLevels; ++Mip)
	{
		if (!DecompressSingleLatentMip(Scope, Mip, LatentDesc.arraySize, OutPayload.LatentSlices, OutError))
		{
			return false;
		}
	}

	return true;
}

bool NTCVTDecompressLatentMip(
	const TArray<uint8>& PayloadBytes,
	int32 TargetLatentMip,
	TArray<FNTCVTLatentSlice>& OutSlices,
	FString& OutError)
{
	OutSlices.Reset();
	FNtcReadScope Scope;
	if (!OpenCpuMetadataScope(PayloadBytes, Scope, OutError))
	{
		return false;
	}

	const ntc::LatentTextureDesc LatentDesc = Scope.Meta->GetLatentTextureDesc();
	if (TargetLatentMip < 0 || TargetLatentMip >= LatentDesc.mipLevels)
	{
		OutError = FString::Printf(
			TEXT("TargetLatentMip %d out of range [0..%d)"),
			TargetLatentMip,
			LatentDesc.mipLevels);
		return false;
	}

	OutSlices.Reserve(LatentDesc.arraySize);
	return DecompressSingleLatentMip(Scope, TargetLatentMip, LatentDesc.arraySize, OutSlices, OutError);
}

#endif // NTC_WITH_LIBNTC
