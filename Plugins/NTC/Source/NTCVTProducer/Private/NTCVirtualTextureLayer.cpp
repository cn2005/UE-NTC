// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVirtualTextureLayer.h"

#include "Engine/Texture2D.h"
#include "NTCSemantic.h"
#include "NTCSubsystem.h"
#include "NTCTextureSet.h"
#include "NTCVTFinalizer.h"
#include "NTCVTLayerLayout.h"
#include "NTCVTPayloadLoader.h"
#include "NTCVTProducerModule.h"
#include "NTCVTProducerState.h"
#include "NTCVTSharedProducerRegistry.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "RHIStaticStates.h"
#include "TextureResource.h"
#include "VT/VirtualTextureBuildSettings.h"
#include "VirtualTexturing.h"

namespace
{
constexpr int32 kPinnedCoarseMipCount = 2;

bool IsSlotNormalSemantic(const FNTCVTTextureSlotMeta& Slot)
{
	FString BaseKey = Slot.Name;
	int32 HashIdx = INDEX_NONE;
	if (BaseKey.FindChar(TEXT('#'), HashIdx))
	{
		BaseKey.LeftInline(HashIdx);
	}
	ENTCChannelSemantic Parsed = ENTCChannelSemantic::Albedo;
	return NTCTryParseSemantic(BaseKey, Parsed) && Parsed == ENTCChannelSemantic::Normal;
}

/**
 * FVirtualTexture2DResource 子类（M1/M2）：
 * 覆写 GetProducerLayerIndex() 返回所属 SlotIndex，通过 FNTCVTSharedProducerRegistry 与同组其它槽位共享
 * 唯一的 ProducerHandle 及 Latent/Weights GPU 资源。
 */
class FNTCVirtualTextureResource : public FVirtualTexture2DResource
{
public:
	FNTCVirtualTextureResource(
		const UNTCVirtualTextureLayer* InOwner,
		const UNTCTextureSet* InTextureSet,
		FNTCVTParsedPayload&& InPayload,
		TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe>&& InCompressedPayload,
		TArray<FNTCVTLayerRuntimeDesc>&& InLayers,
		int32 InSlotIndex,
		uint32 InTileSize,
		uint32 InTileBorderSize,
		bool bInWrapBorder,
		bool bInUseBlockCompression,
		bool bInLazyLatentStreaming,
		int32 InInitialResidentStartMip)
		: Payload(MoveTemp(InPayload))
		, CompressedPayload(MoveTemp(InCompressedPayload))
		, Layers(MoveTemp(InLayers))
		, SlotIndex(InSlotIndex)
		, TileSize(InTileSize)
		, TileBorderSize(InTileBorderSize)
		, InitialResidentStartMip(InInitialResidentStartMip)
	{
		TextureName = InOwner->GetFName();
		PackageName = InOwner->GetOutermost()->GetFName();
		ProducerName = InTextureSet ? InTextureSet->GetFName() : TextureName;

		SharedKey.TextureSet = InTextureSet;
		SharedKey.PayloadSignatureHash = InTextureSet ? GetTypeHash(InTextureSet->SourceSignature) : 0u;
		SharedKey.PayloadSize = InTextureSet ? InTextureSet->GetPayloadSize() : 0;
		SharedKey.TileSize = InTileSize;
		SharedKey.TileBorderSize = InTileBorderSize;
		SharedKey.bWrapBorder = bInWrapBorder;
		SharedKey.bUseBlockCompression = bInUseBlockCompression;
		SharedKey.bLazyLatentStreaming = bInLazyLatentStreaming;

		const FNTCVTLayerRuntimeDesc& MyLayer = Layers[SlotIndex];
		bSRGB = MyLayer.bSRGB;
		Format = MyLayer.PhysicalFormat;

		NumTilesX = FMath::DivideAndRoundUp(static_cast<uint32>(FMath::Max(Payload.ImageWidth, 1)), TileSize);
		NumTilesY = FMath::DivideAndRoundUp(static_cast<uint32>(FMath::Max(Payload.ImageHeight, 1)), TileSize);
		MaxLevel = FMath::CeilLogTwo(FMath::Max(NumTilesX, NumTilesY));
	}

	virtual uint8 GetProducerLayerIndex() const override { return static_cast<uint8>(SlotIndex); }
	virtual uint32 GetNumLayers() const override { return 1; }
	virtual EPixelFormat GetFormat(uint32 LayerIndex) const override { return Format; }
	virtual uint32 GetTileSize() const override { return TileSize; }
	virtual uint32 GetBorderSize() const override { return TileBorderSize; }
	virtual uint32 GetNumTilesX() const override { return NumTilesX; }
	virtual uint32 GetNumTilesY() const override { return NumTilesY; }
	virtual uint32 GetNumMips() const override { return MaxLevel + 1; }
	virtual FIntPoint GetSizeInBlocks() const override { return FIntPoint(1, 1); }

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FNTCVirtualTextureResource::InitRHI);

		FSamplerStateInitializerRHI SamplerInit;
		SamplerInit.Filter = SF_AnisotropicLinear;
		SamplerInit.AddressU = SharedKey.bWrapBorder ? AM_Wrap : AM_Clamp;
		SamplerInit.AddressV = SharedKey.bWrapBorder ? AM_Wrap : AM_Clamp;
		SamplerStateRHI = GetOrCreateSamplerState(SamplerInit);

		// 兜底非空 2D TextureRHI：VT 渲染走 ProducerHandle/AllocatedVT，但缩略图或旧 2D 预览路径可能读取基类 TextureRHI。
		if (GBlackTexture && GBlackTexture->TextureRHI.IsValid())
		{
			TextureRHI = GBlackTexture->TextureRHI;
		}

		ProducerHandle = FNTCVTSharedProducerRegistry::Get().AcquireOrCreate(
			RHICmdList,
			SharedKey,
			ProducerName,
			Payload,
			CompressedPayload,
			Layers,
			NumTilesX,
			NumTilesY,
			MaxLevel,
			InitialResidentStartMip);
		bAcquiredSharedProducer = ProducerHandle.IsValid();

		// 上传/复用完成后释放本 Resource 上的临时 CPU 缓冲。
		Payload.LatentSlices.Empty();
		Payload.WeightsBytes.Empty();
		CompressedPayload.Reset();
	}

	virtual void ReleaseRHI() override
	{
		ProducerHandle = FVirtualTextureProducerHandle();
		FVirtualTexture2DResource::ReleaseRHI();
		if (bAcquiredSharedProducer)
		{
			FNTCVTSharedProducerRegistry::Get().Release(SharedKey);
			bAcquiredSharedProducer = false;
		}
	}

private:
	FName ProducerName;
	FNTCVTSharedProducerKey SharedKey;
	FNTCVTParsedPayload Payload;
	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> CompressedPayload;
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	int32 SlotIndex = 0;
	EPixelFormat Format = PF_BC7;
	uint32 TileSize = 128;
	uint32 TileBorderSize = 4;
	uint32 NumTilesX = 1;
	uint32 NumTilesY = 1;
	uint32 MaxLevel = 0;
	int32 InitialResidentStartMip = 0;
	bool bAcquiredSharedProducer = false;
};

FNTCVTCapabilitySnapshot CaptureRuntimeCapabilities(const UNTCVirtualTextureLayer* Layer)
{
	FNTCVTCapabilitySnapshot Snapshot;
	Snapshot.bVTProducerEnabled = FNTCVTProducerModule::IsVTProducerEnabled();
	Snapshot.bIsD3D12 = GDynamicRHI && GDynamicRHI->GetInterfaceType() == ERHIInterfaceType::D3D12;
	Snapshot.bSupportsSM64 = GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM6;
	Snapshot.bSupportsB4G4R4A4 = GPixelFormats[PF_B4G4R4A4].Supported;
	Snapshot.bLibNTCLoaded = UNTCSubsystem::IsLibraryLoaded();
	Snapshot.bHasValidNtcPayload = Layer && Layer->TextureSet && Layer->TextureSet->GetPayloadSize() > 0;
	Snapshot.bHasSourceSVTFallback = Layer && Layer->FallbackSourceVT && Layer->FallbackSourceVT->VirtualTextureStreaming;
	return Snapshot;
}
} // namespace

UNTCVirtualTextureLayer::UNTCVirtualTextureLayer(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	VirtualTextureStreaming = true;
}

void UNTCVirtualTextureLayer::SyncMetadataFromTextureSet()
{
	VirtualTextureStreaming = true;
	if (!TextureSet)
	{
		return;
	}
	if (TextureSet->Channels.Num() > 0)
	{
		SlotIndex = FMath::Clamp(SlotIndex, 0, FMath::Min(TextureSet->Channels.Num(), FNTCVTLayerLayout::MaxLayersPerProducer) - 1);
	}
	else
	{
		SlotIndex = FMath::Max(SlotIndex, 0);
	}
	if (!TextureSet->Channels.IsValidIndex(SlotIndex))
	{
		return;
	}
	const FNTCChannelSlot& Slot = TextureSet->Channels[SlotIndex];
	SRGB = NTCIsSRGB(Slot.Semantic);
	if (Slot.Semantic == ENTCChannelSemantic::Normal)
	{
		CompressionSettings = TC_Normalmap;
	}
	else if (NTCChannelCount(Slot.Semantic, /*bHasAlpha=*/false) == 1)
	{
		CompressionSettings = TC_Grayscale;
	}
	else
	{
		CompressionSettings = SRGB ? TC_Default : TC_Masks;
	}
}

void UNTCVirtualTextureLayer::PostLoad()
{
	SyncMetadataFromTextureSet();
	Super::PostLoad();
}

FTextureResource* UNTCVirtualTextureLayer::CreateResource()
{
	const FNTCVTCapabilitySnapshot Snapshot = CaptureRuntimeCapabilities(this);
	const FNTCVTCapabilityResult Policy = FNTCVTCapabilityPolicy::Evaluate(Snapshot);

	const TCHAR* ActiveRHI = GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None");
	if (Policy.Decision == ENTCVTFallbackDecision::FallbackToSourceSVT)
	{
		UE_LOG(LogNTCVT, Warning, TEXT("Asset=%s Phase=CreateResource RHI=%s Fallback=SourceSVT Target=%s Reason=%s"),
			*GetName(), ActiveRHI, FallbackSourceVT ? *FallbackSourceVT->GetName() : TEXT("None"), *Policy.Reason);
		return nullptr;
	}
	if (Policy.Decision == ENTCVTFallbackDecision::RejectWithError)
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource RHI=%s Rejected Reason=%s"),
			*GetName(), ActiveRHI, *Policy.Reason);
		return nullptr;
	}

	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> PayloadBytes = MakeShared<TArray<uint8>, ESPMode::ThreadSafe>();
	if (!TextureSet->CopyCompressedPayload(*PayloadBytes))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource RHI=%s failed to copy .ntc payload from %s"),
			*GetName(), ActiveRHI, *TextureSet->GetName());
		return nullptr;
	}

	const bool bLazyLatent = FNTCVTProducerModule::UseLazyLatentStreaming();
	// 单次解析：按需流送模式仅解压最粗 kPinnedCoarseMipCount 级常驻，关闭时全量解压。
	FNTCVTParsedPayload Parsed;
	FString LoadError;
	const int32 MaxCoarseMips = bLazyLatent ? kPinnedCoarseMipCount : 0;
	if (!NTCVTLoadPayloadForGPU(*PayloadBytes, Parsed, LoadError, MaxCoarseMips))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=LoadPayload RHI=%s %s"), *GetName(), ActiveRHI, *LoadError);
		return nullptr;
	}
	const int32 InitialResidentStartMip = Parsed.InitialResidentStartMip;

	if (!Parsed.Slots.IsValidIndex(SlotIndex) || SlotIndex >= FNTCVTLayerLayout::MaxLayersPerProducer)
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource RHI=%s SlotIndex=%d out of range [0..%d)"),
			*GetName(), ActiveRHI, SlotIndex, FMath::Min(Parsed.Slots.Num(), FNTCVTLayerLayout::MaxLayersPerProducer));
		return nullptr;
	}

	const bool bUseBCn = FNTCVTProducerModule::UseBlockCompression();
	const int32 TotalLayers = FMath::Min(Parsed.Slots.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);
	TArray<FNTCVTLayerRuntimeDesc> LayerDescs;
	LayerDescs.Reserve(TotalLayers);
	for (int32 Idx = 0; Idx < TotalLayers; ++Idx)
	{
		const FNTCVTTextureSlotMeta& Slot = Parsed.Slots[Idx];
		FNTCVTLayerRuntimeDesc Desc;
		Desc.FirstChannel = Slot.FirstChannel;
		Desc.NumChannels = Slot.NumChannels;
		Desc.bSRGB = Slot.bSRGB;
		Desc.bIsNormal = IsSlotNormalSemantic(Slot);
		Desc.PhysicalFormat = FNTCVTLayerLayout::ResolvePhysicalPoolFormat(Slot.NumChannels, Desc.bIsNormal, bUseBCn);
		LayerDescs.Add(Desc);
	}

	CachedWidth = Parsed.ImageWidth;
	CachedHeight = Parsed.ImageHeight;
	SRGB = LayerDescs[SlotIndex].bSRGB;
	if (LayerDescs[SlotIndex].bIsNormal)
	{
		CompressionSettings = TC_Normalmap;
	}
	else if (LayerDescs[SlotIndex].NumChannels == 1)
	{
		CompressionSettings = TC_Grayscale;
	}
	else
	{
		CompressionSettings = LayerDescs[SlotIndex].bSRGB ? TC_Default : TC_Masks;
	}

	FVirtualTextureBuildSettings DefaultVTSettings;
	DefaultVTSettings.Init();
	const int32 RequestedTileSize = bUseProjectVTTileSettings ? DefaultVTSettings.TileSize : TileSize;
	const int32 RequestedBorderSize = bUseProjectVTTileSettings ? DefaultVTSettings.TileBorderSize : TileBorderSize;
	const uint32 FinalTileSize = FVirtualTextureBuildSettings::ClampAndAlignTileSize(RequestedTileSize);
	const uint32 FinalBorderSize = FVirtualTextureBuildSettings::ClampAndAlignTileBorderSize(RequestedBorderSize);

	UE_LOG(LogNTCVT, Display,
		TEXT("Asset=%s Phase=CreateResource Slot=%d/%d (%s) %dx%d Mips=%d Latent=%dx%dx%d(%d mips,PinnedFrom=%d) Tile=%u+%u PoolFmt=%s sRGB=%d"),
		*GetName(),
		SlotIndex,
		TotalLayers,
		*Parsed.Slots[SlotIndex].Name,
		Parsed.ImageWidth,
		Parsed.ImageHeight,
		Parsed.ImageMips,
		Parsed.LatentWidth,
		Parsed.LatentHeight,
		Parsed.LatentArraySize,
		Parsed.LatentMipLevels,
		InitialResidentStartMip,
		FinalTileSize,
		FinalBorderSize,
		GPixelFormats[LayerDescs[SlotIndex].PhysicalFormat].Name,
		SRGB ? 1 : 0);

	return new FNTCVirtualTextureResource(
		this,
		TextureSet,
		MoveTemp(Parsed),
		MoveTemp(PayloadBytes),
		MoveTemp(LayerDescs),
		SlotIndex,
		FinalTileSize,
		FinalBorderSize,
		bWrapBorder,
		bUseBCn,
		bLazyLatent,
		InitialResidentStartMip);
}

ETextureClass UNTCVirtualTextureLayer::GetTextureClass() const
{
	return ETextureClass::TwoD;
}

EMaterialValueType UNTCVirtualTextureLayer::GetMaterialType() const
{
	return MCT_TextureVirtual;
}

float UNTCVirtualTextureLayer::GetSurfaceWidth() const
{
	return static_cast<float>(CachedWidth > 0 ? CachedWidth : TileSize);
}

float UNTCVirtualTextureLayer::GetSurfaceHeight() const
{
	return static_cast<float>(CachedHeight > 0 ? CachedHeight : TileSize);
}

#if WITH_EDITOR
void UNTCVirtualTextureLayer::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	SyncMetadataFromTextureSet();
	Super::PostEditChangeProperty(PropertyChangedEvent);
	UpdateResource();
}
#endif
