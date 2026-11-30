// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "NTCVTLayerLayout.h"
#include "NTCVTPayloadLoader.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "Templates/Atomic.h"
#include "VirtualTexturing.h"

struct FNTCVTSharedProducerEntry;

constexpr int32 kNTCVTMaxColorMips = 16;

struct FNTCVTLayerRuntimeDesc
{
	int32 FirstChannel = 0;
	int32 NumChannels = 3;
	bool bSRGB = false;
	bool bIsNormal = false;
	EPixelFormat PhysicalFormat = PF_BC7;
};

struct FNTCVTSharedProducerInitDesc
{
	uint64 ProducerId = 0;
	FVTProducerDescription ProducerDesc;
	FNTCVTShaderConstants Constants;
	FShaderResourceViewRHIRef LatentSRV;
	FShaderResourceViewRHIRef WeightsSRV;
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;
	int32 LatentMipCount = 1;
	int32 InitialResidentStartMip = 0;
	TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> OwnerEntry;
};

/**
 * 方案 A M1/M2 终结器：
 * - Pass 1：单次 FNTCPageDecompressCS Dispatch 仅运行 1 次 MLP 推理，同时产出本页全部激活 PBR 图层；
 * - Pass 2：若启用 BCn，复用 UE 内建 FCopyCompressCS + GRHISupportsUAVFormatAliasing 编码并直写 BC7/BC5/BC4 物理池。
 */
class FNTCVirtualTextureFinalizer : public IVirtualTextureFinalizer
{
public:
	struct FTileEntry
	{
		FVTProduceTargetLayer Targets[FNTCVTLayerLayout::MaxLayersPerProducer];
		uint64 VAddress = 0;
		uint8 VLevel = 0;
		uint8 LayerMask = 0;
	};

	FNTCVirtualTextureFinalizer(const FNTCVTSharedProducerInitDesc& InInit, TAtomic<uint64>& InPagesProducedCounter);
	virtual ~FNTCVirtualTextureFinalizer() = default;

	void AddTile(const FTileEntry& InTile);
	virtual void Finalize(FRDGBuilder& GraphBuilder) override;

private:
	uint64 ProducerId = 0;
	FVTProducerDescription ProducerDesc;
	FNTCVTShaderConstants Constants;
	FShaderResourceViewRHIRef LatentSRV;
	FShaderResourceViewRHIRef WeightsSRV;
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;
	TAtomic<uint64>& PagesProducedCounter;
	mutable FCriticalSection TilesMutex;
	TArray<FTileEntry> TilesToRender;
};
