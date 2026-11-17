#include "NTCCompress.h"

#include "Core/NtcCompress.h"
#include "Core/NtcDecode.h"

#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

bool NTCCompressTextureSet(
	const FNTCCompressRequest& Request,
	TFunction<void(const FNTCCompressProgress&)> OnProgress,
	const TAtomic<bool>* Cancel,
	TArray<uint8>& OutFileBytes,
	float& OutActualBitsPerPixel,
	FString& OutError)
{
	OutFileBytes.Reset();
	OutActualBitsPerPixel = 0.f;
	if (!ntc_is_library_loaded())
	{
		OutError = TEXT("LibNTC SDK is not in Plugins/NTC/ThirdParty/LibNTC.");
		return false;
	}

	const FString TempPath = FPaths::CreateTempFilename(FPlatformProcess::UserTempDir(), TEXT("ntc-"), TEXT(".ntc"));
	const FTCHARToUTF8 TempUtf8(*TempPath);

	NtcCompressRequest CoreRequest;
	CoreRequest.width = Request.Width;
	CoreRequest.height = Request.Height;
	CoreRequest.mips = Request.Mips;
	CoreRequest.bits_per_pixel = Request.BitsPerPixel;
	CoreRequest.training_steps = Request.TrainingSteps;
	CoreRequest.output_path = TempUtf8.Get();
	CoreRequest.textures.reserve(Request.Channels.Num());
	for (const FNTCCompressChannel& Channel : Request.Channels)
	{
		NtcCompressChannel CoreChannel;
		CoreChannel.name = TCHAR_TO_UTF8(*Channel.Name);
		CoreChannel.num_channels = Channel.NumChannels;
		CoreChannel.srgb = Channel.bSRGB;
		CoreChannel.bc_format = Channel.BcFormat;
		CoreChannel.mip_rgba8.reserve(Channel.MipRGBA8.Num());
		for (const TArray<uint8>& Mip : Channel.MipRGBA8)
		{
			CoreChannel.mip_rgba8.emplace_back(Mip.GetData(), Mip.GetData() + Mip.Num());
		}
		CoreRequest.textures.push_back(std::move(CoreChannel));
	}

	std::atomic<bool> CancelFlag{false};
	CoreRequest.on_log = [&](const NtcCompressProgress& Progress, const char*)
	{
		if (Cancel && Cancel->Load())
		{
			CancelFlag.store(true);
		}
		if (OnProgress)
		{
			FNTCCompressProgress Copy;
			Copy.Step = Progress.step;
			Copy.Total = Progress.total;
			Copy.Loss = Progress.loss;
			OnProgress(Copy);
		}
	};

	NtcCompressProgress CoreProgress;
	std::string CoreError;
	float ActualBpp = 0.f;
	const bool bOk = ntc_compress_texture_set(CoreRequest, &CancelFlag, &CoreProgress, &ActualBpp, CoreError);
	if (bOk && !FFileHelper::LoadFileToArray(OutFileBytes, *TempPath))
	{
		CoreError = "Failed to read the temporary .ntc file.";
	}
	IFileManager::Get().Delete(*TempPath);
	if (!bOk || OutFileBytes.Num() == 0)
	{
		OutError = UTF8_TO_TCHAR(CoreError.c_str());
		OutFileBytes.Reset();
		return false;
	}
	OutError.Reset();
	OutActualBitsPerPixel = ActualBpp;
	return true;
}
