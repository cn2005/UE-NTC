// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "NTCVTFinalizer.h"
#include "NTCVTPayloadLoader.h"
#include "NTCVTProducerState.h"
#include "Templates/Atomic.h"
#include "VirtualTexturing.h"

struct FNTCVTSharedProducerEntry;

/**
 * 方案 A M2 多图层共享 VT Producer（实现 IVirtualTexture）：
 * - 注意：UE 5.8 FVirtualTextureSystem::BeginUpdate 在 FRDGBuilder::AddCommandListSetupTask 后台工作线程
 *   中调用 RequestPageData / ProducePageData，因此 RequestGate 与全局 Registry 必须线程安全；
 * - 按 Inference.hlsli:230-233 检查双级 neuralMip / neuralMip+1 驻留状态；
 * - 未驻留时触发后台线程异步 GDeflate 解压并返回 Pending（绝不阻塞渲染线程或 RDG 工作线程）；
 * - 均驻留时刷新全局 LRU 帧号并执行 r.NTC.VT.MaxPagesPerFrame 帧级节流。
 */
class FNTCVirtualTextureProducer : public IVirtualTexture
{
public:
	FNTCVirtualTextureProducer(const FNTCVTSharedProducerInitDesc& InInit, TAtomic<uint64>& InPagesProducedCounter);
	virtual ~FNTCVirtualTextureProducer() override = default;

	void OnNeuralMipUploaded(int32 NeuralMip);
	void OnNeuralMipEvicted(int32 NeuralMip);

	virtual bool IsPageStreamed(uint8 vLevel, uint32 vAddress) const override;

	virtual FVTRequestPageResult RequestPageData(
		FRHICommandListBase& RHICmdList,
		const FVirtualTextureProducerHandle& ProducerHandle,
		uint8 LayerMask,
		uint8 vLevel,
		uint64 vAddress,
		EVTRequestPagePriority Priority) override;

	virtual IVirtualTextureFinalizer* ProducePageData(
		FRHICommandListBase& RHICmdList,
		ERHIFeatureLevel::Type FeatureLevel,
		EVTProducePageFlags Flags,
		const FVirtualTextureProducerHandle& ProducerHandle,
		uint8 LayerMask,
		uint8 vLevel,
		uint64 vAddress,
		uint64 RequestHandle,
		const FVTProduceTargetLayer* TargetLayers) override;

private:
	uint64 ProducerId = 0;
	TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> OwnerEntry;
	FNTCVTShaderConstants Constants;
	int32 NumLayers = 1;
	int32 LatentMipCount = 1;
	mutable FCriticalSection GateMutex;
	FNTCVTPageRequestGate RequestGate;
	FNTCVirtualTextureFinalizer Finalizer;
	uint32 LastRequestFrameNumber = MAX_uint32;
};
