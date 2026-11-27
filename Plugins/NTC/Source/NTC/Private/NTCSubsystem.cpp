#include "NTCSubsystem.h"

#include "Core/NtcDecode.h"
#include "NTCCompress.h"
#include "NTCInferenceMode.h"
#include "NTCLog.h"

namespace
{
FNTCRuntimeStats GRuntimeStats;
}

bool UNTCSubsystem::IsAvailable() const
{
	FString Error;
	return NTCPrepareRuntime(Error);
}

int32 UNTCSubsystem::GetSupportedModes() const
{
	FString Error;
	if (!NTCPrepareRuntime(Error))
	{
		return 0;
	}
	return static_cast<int32>(ENTCSupportedModeFlags::OnLoad);
}

bool UNTCSubsystem::WarmupDevice(float& OutWarmupMs)
{
	const double Start = FPlatformTime::Seconds();
	FString Error;
	const bool bOk = NTCPrepareRuntime(Error);
	OutWarmupMs = static_cast<float>((FPlatformTime::Seconds() - Start) * 1000.0);
	if (bOk)
	{
		UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=None API=DX12 Phase=Warmup warmup_ms=%.2f"), OutWarmupMs);
	}
	else
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=None API=DX12 Phase=Warmup failed: %s"), *Error);
	}
	return bOk;
}

FNTCRuntimeStats UNTCSubsystem::GetRuntimeStats() const
{
	return GRuntimeStats;
}

void UNTCSubsystem::ResetRuntimeStats()
{
	GRuntimeStats = FNTCRuntimeStats();
}

void UNTCSubsystem::RecordDecodeTiming(const int32 TextureCount, const float DecodeMs, const float UploadMs)
{
	GRuntimeStats.DecodedSetCount += 1;
	GRuntimeStats.DecodedTextureCount += TextureCount;
	GRuntimeStats.TotalDecodeMs += DecodeMs;
	GRuntimeStats.TotalUploadMs += UploadMs;
	GRuntimeStats.LastDecodeMs = DecodeMs;
	GRuntimeStats.LastUploadMs = UploadMs;
}

bool UNTCSubsystem::IsLibraryLoaded()
{
	return ntc_is_library_loaded();
}
