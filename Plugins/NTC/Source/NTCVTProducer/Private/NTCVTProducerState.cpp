// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTProducerState.h"

namespace
{
FNTCVTCapabilityResult MakeFallbackOrReject(const FNTCVTCapabilitySnapshot& Snapshot, const TCHAR* Reason)
{
	FNTCVTCapabilityResult Result;
	// PA5：仅当仍保留源 SVT 资产时才允许回退原生 SVT，严禁静默回退 v1 On-Load。
	Result.Decision = Snapshot.bHasSourceSVTFallback
		? ENTCVTFallbackDecision::FallbackToSourceSVT
		: ENTCVTFallbackDecision::RejectWithError;
	Result.Reason = Reason;
	return Result;
}
}

FNTCVTCapabilityResult FNTCVTCapabilityPolicy::Evaluate(const FNTCVTCapabilitySnapshot& Snapshot)
{
	if (!Snapshot.bVTProducerEnabled)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("r.NTC.VT.Enable is 0"));
	}
	if (!Snapshot.bIsD3D12)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("Active RHI is not D3D12"));
	}
	if (!Snapshot.bSupportsSM64)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("GPU/RHI does not support SM 6.4+ (DP4a)"));
	}
	if (!Snapshot.bSupportsB4G4R4A4)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("PF_B4G4R4A4 is not supported by active RHI"));
	}
	if (!Snapshot.bLibNTCLoaded)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("libntc.dll is not loaded"));
	}
	if (!Snapshot.bHasValidNtcPayload)
	{
		return MakeFallbackOrReject(Snapshot, TEXT("UNTCTextureSet has no valid .ntc payload"));
	}

	FNTCVTCapabilityResult Ok;
	Ok.Decision = ENTCVTFallbackDecision::UseNTCVT;
	return Ok;
}

void FNTCVTPageRequestGate::Initialize(uint8 InMaxLevel, int32 InMaxPagesPerFrame)
{
	bInitialized = true;
	bDeviceLost = false;
	MaxLevel = InMaxLevel;
	MaxPagesPerFrame = FMath::Max(1, InMaxPagesPerFrame);
	PagesDispatchedThisFrame = 0;
	ResidentNeuralMips.Reset();
	PendingNeuralMips.Reset();
}

void FNTCVTPageRequestGate::BeginFrame(int32 InMaxPagesPerFrame)
{
	MaxPagesPerFrame = FMath::Max(1, InMaxPagesPerFrame);
	PagesDispatchedThisFrame = 0;
}

EVTRequestPageStatus FNTCVTPageRequestGate::EvaluateRequest(uint8 VLevel, int32 RequiredNeuralMip, bool& OutShouldScheduleLoad)
{
	OutShouldScheduleLoad = false;

	if (!bInitialized || bDeviceLost || VLevel > MaxLevel)
	{
		return EVTRequestPageStatus::Invalid;
	}

	if (ResidentNeuralMips.Contains(RequiredNeuralMip))
	{
		if (PagesDispatchedThisFrame >= MaxPagesPerFrame)
		{
			return EVTRequestPageStatus::Saturated;
		}
		++PagesDispatchedThisFrame;
		return EVTRequestPageStatus::Available;
	}

	if (!PendingNeuralMips.Contains(RequiredNeuralMip))
	{
		PendingNeuralMips.Add(RequiredNeuralMip);
		OutShouldScheduleLoad = true;
	}
	return EVTRequestPageStatus::Pending;
}

void FNTCVTPageRequestGate::MarkNeuralMipResident(int32 NeuralMip)
{
	PendingNeuralMips.Remove(NeuralMip);
	ResidentNeuralMips.Add(NeuralMip);
}

void FNTCVTPageRequestGate::EvictNeuralMip(int32 NeuralMip)
{
	ResidentNeuralMips.Remove(NeuralMip);
	PendingNeuralMips.Remove(NeuralMip);
}

void FNTCVTPageRequestGate::MarkDeviceLost()
{
	bDeviceLost = true;
}

void FNTCVTPageRequestGate::Reset()
{
	bInitialized = false;
	bDeviceLost = false;
	MaxLevel = 0;
	PagesDispatchedThisFrame = 0;
	ResidentNeuralMips.Reset();
	PendingNeuralMips.Reset();
}
