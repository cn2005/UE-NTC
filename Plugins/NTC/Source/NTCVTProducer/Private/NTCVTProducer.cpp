// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTProducer.h"

#include "Misc/ScopeLock.h"
#include "NTCVTLayerLayout.h"
#include "NTCVTProducerModule.h"
#include "NTCVTSharedProducerRegistry.h"
#include "RenderingThread.h"

namespace
{
int32 GetNeuralMipForColorMip(const FNTCVTShaderConstants& Constants, uint8 VLevel)
{
	const int32 ClampedMip = FMath::Clamp(static_cast<int32>(VLevel), 0, kNTCVTMaxColorMips - 1);
	// ColorMips[i].X 为 NtcColorMipConstants::neuralMip（见 InferenceConstants.h）。
	return Constants.ColorMips[ClampedMip].X;
}
} // namespace

FNTCVirtualTextureProducer::FNTCVirtualTextureProducer(
	const FNTCVTSharedProducerInitDesc& InInit,
	TAtomic<uint64>& InPagesProducedCounter)
	: ProducerId(InInit.ProducerId)
	, OwnerEntry(InInit.OwnerEntry)
	, Constants(InInit.Constants)
	, NumLayers(FMath::Min(InInit.Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer))
	, LatentMipCount(FMath::Max(InInit.LatentMipCount, 1))
	, Finalizer(InInit, InPagesProducedCounter)
{
	RequestGate.Initialize(InInit.ProducerDesc.MaxLevel, FNTCVTProducerModule::GetMaxPagesPerFrame());
	for (int32 Mip = InInit.InitialResidentStartMip; Mip < LatentMipCount; ++Mip)
	{
		RequestGate.MarkNeuralMipResident(Mip);
	}
}

void FNTCVirtualTextureProducer::OnNeuralMipUploaded(int32 NeuralMip)
{
	FScopeLock Lock(&GateMutex);
	RequestGate.MarkNeuralMipResident(NeuralMip);
}

void FNTCVirtualTextureProducer::OnNeuralMipEvicted(int32 NeuralMip)
{
	FScopeLock Lock(&GateMutex);
	RequestGate.EvictNeuralMip(NeuralMip);
}

bool FNTCVirtualTextureProducer::IsPageStreamed(uint8 vLevel, uint32 vAddress) const
{
	return false;
}

FVTRequestPageResult FNTCVirtualTextureProducer::RequestPageData(
	FRHICommandListBase& RHICmdList,
	const FVirtualTextureProducerHandle& ProducerHandle,
	uint8 LayerMask,
	uint8 vLevel,
	uint64 vAddress,
	EVTRequestPagePriority Priority)
{
	if (!FNTCVTProducerModule::IsVTProducerEnabled())
	{
		return FVTRequestPageResult(EVTRequestPageStatus::Invalid, 0u);
	}

	const uint32 CurrentFrame = GFrameNumberRenderThread;
	const int32 MaxPagesPerFrame = FNTCVTProducerModule::GetMaxPagesPerFrame();

	const int32 NeuralMipA = GetNeuralMipForColorMip(Constants, vLevel);
	if (NeuralMipA < 0 || NeuralMipA >= LatentMipCount)
	{
		return FVTRequestPageResult(EVTRequestPageStatus::Invalid, 0u);
	}
	// Inference.hlsli:230-233 同时采样 neuralMip 与 neuralMip+1 两级 Latent，需确保两者均已驻留。
	const int32 NeuralMipB = FMath::Min(NeuralMipA + 1, LatentMipCount - 1);

	FNTCVTSharedProducerRegistry::Get().RecordPageMiss(ProducerId, vLevel, vAddress);

	bool bReadyA = false;
	bool bReadyB = true;
	bool bScheduleA = false;
	bool bScheduleB = false;
	EVTRequestPageStatus StatusA = EVTRequestPageStatus::Available;
	EVTRequestPageStatus StatusB = EVTRequestPageStatus::Available;

	{
		FScopeLock Lock(&GateMutex);
		// 按渲染线程帧号重置每帧页预算，避免 RequestPageData 返回 Available 但未触发 Finalize 时永久 Saturated 活锁。
		if (LastRequestFrameNumber != CurrentFrame)
		{
			LastRequestFrameNumber = CurrentFrame;
			RequestGate.BeginFrame(MaxPagesPerFrame);
		}

		bReadyA = RequestGate.IsNeuralMipResident(NeuralMipA);
		if (!bReadyA)
		{
			StatusA = RequestGate.EvaluateRequest(vLevel, NeuralMipA, bScheduleA);
		}

		if (NeuralMipB != NeuralMipA)
		{
			bReadyB = RequestGate.IsNeuralMipResident(NeuralMipB);
			if (!bReadyB)
			{
				StatusB = RequestGate.EvaluateRequest(vLevel, NeuralMipB, bScheduleB);
			}
		}
	}

	// 释放 GateMutex 后再调度后台任务与访问全局 Registry，避免嵌套加锁导致死锁。
	if (bScheduleA)
	{
		FNTCVTSharedProducerRegistry::ScheduleAsyncLatentMipLoad(OwnerEntry, NeuralMipA);
	}
	if (bScheduleB)
	{
		FNTCVTSharedProducerRegistry::ScheduleAsyncLatentMipLoad(OwnerEntry, NeuralMipB);
	}
	if (!bReadyA)
	{
		if (StatusA == EVTRequestPageStatus::Pending)
		{
			FNTCVTSharedProducerRegistry::Get().RecordPendingResponse();
		}
		else if (StatusA == EVTRequestPageStatus::Saturated)
		{
			FNTCVTSharedProducerRegistry::Get().RecordSaturatedResponse();
		}
		return FVTRequestPageResult(StatusA, 0u);
	}
	if (!bReadyB)
	{
		if (StatusB == EVTRequestPageStatus::Pending)
		{
			FNTCVTSharedProducerRegistry::Get().RecordPendingResponse();
		}
		else if (StatusB == EVTRequestPageStatus::Saturated)
		{
			FNTCVTSharedProducerRegistry::Get().RecordSaturatedResponse();
		}
		return FVTRequestPageResult(StatusB, 0u);
	}

	// 两级 Latent 均已驻留：刷新全局 LRU 时间戳，并受全局 + 单 Producer 每帧页预算共同节流。
	FNTCVTSharedProducerRegistry::Get().TouchCache(ProducerId, NeuralMipA, CurrentFrame);
	if (NeuralMipB != NeuralMipA)
	{
		FNTCVTSharedProducerRegistry::Get().TouchCache(ProducerId, NeuralMipB, CurrentFrame);
	}

	if (!FNTCVTSharedProducerRegistry::Get().TryConsumeGlobalPageBudget(CurrentFrame, MaxPagesPerFrame))
	{
		FNTCVTSharedProducerRegistry::Get().RecordSaturatedResponse();
		return FVTRequestPageResult(EVTRequestPageStatus::Saturated, 0u);
	}

	bool bUnusedSchedule = false;
	EVTRequestPageStatus Status = EVTRequestPageStatus::Invalid;
	{
		FScopeLock Lock(&GateMutex);
		Status = RequestGate.EvaluateRequest(vLevel, NeuralMipA, bUnusedSchedule);
	}
	if (Status == EVTRequestPageStatus::Pending)
	{
		FNTCVTSharedProducerRegistry::Get().RecordPendingResponse();
	}
	else if (Status == EVTRequestPageStatus::Saturated)
	{
		FNTCVTSharedProducerRegistry::Get().RecordSaturatedResponse();
	}
	return FVTRequestPageResult(Status, 0u);
}

IVirtualTextureFinalizer* FNTCVirtualTextureProducer::ProducePageData(
	FRHICommandListBase& RHICmdList,
	ERHIFeatureLevel::Type FeatureLevel,
	EVTProducePageFlags Flags,
	const FVirtualTextureProducerHandle& ProducerHandle,
	uint8 LayerMask,
	uint8 vLevel,
	uint64 vAddress,
	uint64 RequestHandle,
	const FVTProduceTargetLayer* TargetLayers)
{
	if (!TargetLayers)
	{
		return nullptr;
	}

	const uint8 ActiveMask = FNTCVTLayerLayout::ClampLayerMask(NumLayers, LayerMask);
	if (ActiveMask == 0u)
	{
		return nullptr;
	}

	FNTCVirtualTextureFinalizer::FTileEntry Entry;
	Entry.VAddress = vAddress;
	Entry.VLevel = vLevel;
	Entry.LayerMask = ActiveMask;
	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		if ((ActiveMask & (1u << LayerIdx)) != 0u)
		{
			Entry.Targets[LayerIdx] = TargetLayers[LayerIdx];
		}
	}
	Finalizer.AddTile(Entry);
	return &Finalizer;
}
