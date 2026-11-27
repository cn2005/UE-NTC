// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVirtualTextureLayer.h"

#include "Engine/Texture2D.h"
#include "EngineModule.h"
#include "GlobalShader.h"
#include "NTCPageDecompressShader.h"
#include "NTCSubsystem.h"
#include "NTCTextureSet.h"
#include "NTCVTPageMath.h"
#include "NTCVTPayloadLoader.h"
#include "NTCVTProducerModule.h"
#include "NTCVTProducerState.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "RHIStaticStates.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RendererInterface.h"
#include "TextureResource.h"
#include "VT/VirtualTextureBuildSettings.h"
#include "VirtualTextureEnum.h"
#include "VirtualTexturing.h"

namespace
{
constexpr int32 kMaxNtcColorMips = 16;
constexpr int32 kBgra4BytesPerPixel = 2;

int32 GetNeuralMipForColorMip(const FNTCVTShaderConstants& Constants, uint8 VLevel)
{
	const int32 ClampedMip = FMath::Clamp(static_cast<int32>(VLevel), 0, kMaxNtcColorMips - 1);
	// ColorMips[i].X 为 NtcColorMipConstants::neuralMip（见 InferenceConstants.h）。
	return Constants.ColorMips[ClampedMip].X;
}

/**
 * 方案 A 终结器：在 UE RDG 管线内批量调度 FNTCPageDecompressCS，将缺页结果直接写入 VT 物理池槽位。
 */
class FNTCVirtualTextureFinalizer : public IVirtualTextureFinalizer
{
public:
	struct FTileEntry
	{
		FVTProduceTargetLayer Target;
		uint64 VAddress = 0;
		uint8 VLevel = 0;
	};

	FNTCVirtualTextureFinalizer(
		const FVTProducerDescription& InProducerDesc,
		const FNTCVTShaderConstants& InConstants,
		FShaderResourceViewRHIRef InLatentSRV,
		FShaderResourceViewRHIRef InWeightsSRV,
		int32 InFirstChannel,
		int32 InNumChannels,
		bool bInWrapBorder,
		bool bInDestSRGB,
		FNTCVTPageRequestGate& InRequestGate)
		: ProducerDesc(InProducerDesc)
		, Constants(InConstants)
		, LatentSRV(MoveTemp(InLatentSRV))
		, WeightsSRV(MoveTemp(InWeightsSRV))
		, FirstChannel(InFirstChannel)
		, NumChannels(InNumChannels)
		, bWrapBorder(bInWrapBorder)
		, bDestSRGB(bInDestSRGB)
		, RequestGate(InRequestGate)
	{
	}

	virtual ~FNTCVirtualTextureFinalizer() = default;

	void AddTile(const FTileEntry& InTile)
	{
		TilesToRender.Add(InTile);
	}

	virtual void Finalize(FRDGBuilder& GraphBuilder) override
	{
		if (TilesToRender.IsEmpty() || !LatentSRV.IsValid() || !WeightsSRV.IsValid())
		{
			TilesToRender.Reset();
			RequestGate.BeginFrame(FNTCVTProducerModule::GetMaxPagesPerFrame());
			return;
		}

		FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
		TShaderMapRef<FNTCPageDecompressCS> ComputeShader(GlobalShaderMap);
		FRHISamplerState* LatentSampler = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI();

		for (const FTileEntry& Tile : TilesToRender)
		{
			IPooledRenderTarget* DestRenderTarget = Tile.Target.PooledRenderTarget;
			if (!DestRenderTarget)
			{
				continue;
			}

			FNTCVTPageCoordInput CoordInput;
			CoordInput.VAddress = Tile.VAddress;
			CoordInput.VLevel = Tile.VLevel;
			CoordInput.TileSize = static_cast<int32>(ProducerDesc.TileSize);
			CoordInput.BorderSize = static_cast<int32>(ProducerDesc.TileBorderSize);

			const FNTCVTPageRect SrcRect = FNTCVTPageMath::ComputePageSourceRect(CoordInput);
			const FIntPoint DestOrigin = FNTCVTPageMath::ComputePhysicalDestOrigin(
				FIntPoint(Tile.Target.pPageLocation.X, Tile.Target.pPageLocation.Y),
				CoordInput.TileSize,
				CoordInput.BorderSize);

			FRDGTextureRef DestTexture = GraphBuilder.RegisterExternalTexture(DestRenderTarget, ERDGTextureFlags::None);

			FNTCPageDecompressCS::FParameters* PassParams = GraphBuilder.AllocParameters<FNTCPageDecompressCS::FParameters>();
			PassParams->LatentTexture = LatentSRV;
			PassParams->LatentSampler = LatentSampler;
			PassParams->WeightsBuffer = WeightsSRV;
			// 对 PF_B8G8R8A8（sRGB 物理池在 D3D12 下底层为 TYPELESS）创建 UNORM UAV，
			// Shader 输出与目标颜色空间一致的值（sRGB 贴图保持 sRGB 编码值直写，硬件采样物理池时自动解码）。
			PassParams->OutputTexture = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(DestTexture, 0, PF_B8G8R8A8));

			for (int32 Mip = 0; Mip < kMaxNtcColorMips; ++Mip)
			{
				PassParams->ColorMips[Mip] = Constants.ColorMips[Mip];
			}
			PassParams->NetworkWeightOffsets = Constants.NetworkWeightOffsets;
			PassParams->NetworkBiasOffsets = Constants.NetworkBiasOffsets;
			PassParams->NetworkScaleOffsets = Constants.NetworkScaleOffsets;
			PassParams->ImageWidth = Constants.ImageWidth;
			PassParams->ImageHeight = Constants.ImageHeight;
			PassParams->ImageMips = Constants.ImageMips;
			PassParams->ValidChannelMask = Constants.ValidChannelMask;
			PassParams->ChannelColorSpaces = Constants.ChannelColorSpaces;

			PassParams->PageOrigin = FIntPoint(SrcRect.Left, SrcRect.Top);
			PassParams->PageSize = FIntPoint(SrcRect.Width, SrcRect.Height);
			PassParams->DestOrigin = DestOrigin;
			PassParams->TileSize = CoordInput.TileSize;
			PassParams->MipLevel = static_cast<int32>(Tile.VLevel);
			PassParams->FirstChannel = FirstChannel;
			PassParams->NumChannels = NumChannels;
			PassParams->WrapBorder = bWrapBorder ? 1 : 0;
			// 若物理池纹理标记为 sRGB，保留 NTC 存储的 sRGB 编码直写 UNORM UAV；否则转为线性。
			PassParams->ConvertToLinear = bDestSRGB ? 0 : 1;

			const FIntVector GroupCount = FComputeShaderUtils::GetGroupCount(
				FIntPoint(SrcRect.Width, SrcRect.Height),
				FNTCPageDecompressCS::ThreadGroupSize);

			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("NTC.VT.PageDecompress(Mip=%d,Tile=%dx%d)", Tile.VLevel, SrcRect.Width, SrcRect.Height),
				ComputeShader,
				PassParams,
				GroupCount);
		}

		TilesToRender.Reset();
		RequestGate.BeginFrame(FNTCVTProducerModule::GetMaxPagesPerFrame());
	}

private:
	FVTProducerDescription ProducerDesc;
	FNTCVTShaderConstants Constants;
	FShaderResourceViewRHIRef LatentSRV;
	FShaderResourceViewRHIRef WeightsSRV;
	int32 FirstChannel = 0;
	int32 NumChannels = 3;
	bool bWrapBorder = true;
	bool bDestSRGB = false;
	FNTCVTPageRequestGate& RequestGate;
	TArray<FTileEntry> TilesToRender;
};

/**
 * 方案 A VT Producer（实现 IVirtualTexture）：
 * 通过 FNTCVTPageRequestGate 管理缺页状态机与帧级节流，并将可生产页入队至 Finalizer。
 */
class FNTCVirtualTextureProducer : public IVirtualTexture
{
public:
	FNTCVirtualTextureProducer(
		const FVTProducerDescription& InProducerDesc,
		const FNTCVTShaderConstants& InConstants,
		FShaderResourceViewRHIRef InLatentSRV,
		FShaderResourceViewRHIRef InWeightsSRV,
		int32 InFirstChannel,
		int32 InNumChannels,
		bool bInWrapBorder,
		bool bInDestSRGB,
		int32 InLatentMipCount)
		: Constants(InConstants)
		, Finalizer(
			InProducerDesc,
			InConstants,
			MoveTemp(InLatentSRV),
			MoveTemp(InWeightsSRV),
			InFirstChannel,
			InNumChannels,
			bInWrapBorder,
			bInDestSRGB,
			RequestGate)
	{
		RequestGate.Initialize(InProducerDesc.MaxLevel, FNTCVTProducerModule::GetMaxPagesPerFrame());
		// M0：全部 Latent Mip 在 InitRHI 阶段常驻 GPU，直接标记驻留。
		for (int32 Mip = 0; Mip < InLatentMipCount; ++Mip)
		{
			RequestGate.MarkNeuralMipResident(Mip);
		}
	}

	virtual ~FNTCVirtualTextureProducer() override = default;

	virtual bool IsPageStreamed(uint8 vLevel, uint32 vAddress) const override
	{
		return false;
	}

	virtual FVTRequestPageResult RequestPageData(
		FRHICommandListBase& RHICmdList,
		const FVirtualTextureProducerHandle& ProducerHandle,
		uint8 LayerMask,
		uint8 vLevel,
		uint64 vAddress,
		EVTRequestPagePriority Priority) override
	{
		if (!FNTCVTProducerModule::IsVTProducerEnabled())
		{
			return FVTRequestPageResult(EVTRequestPageStatus::Invalid, 0u);
		}

		// 按渲染线程帧号重置每帧页预算，避免 RequestPageData 返回 Available 但未触发 Finalize 时永久 Saturated 活锁。
		if (LastRequestFrameNumber != GFrameNumberRenderThread)
		{
			LastRequestFrameNumber = GFrameNumberRenderThread;
			RequestGate.BeginFrame(FNTCVTProducerModule::GetMaxPagesPerFrame());
		}

		const int32 RequiredNeuralMip = GetNeuralMipForColorMip(Constants, vLevel);
		if (RequiredNeuralMip < 0)
		{
			return FVTRequestPageResult(EVTRequestPageStatus::Invalid, 0u);
		}

		bool bShouldScheduleLoad = false;
		const EVTRequestPageStatus Status = RequestGate.EvaluateRequest(vLevel, RequiredNeuralMip, bShouldScheduleLoad);
		return FVTRequestPageResult(Status, 0u);
	}

	virtual IVirtualTextureFinalizer* ProducePageData(
		FRHICommandListBase& RHICmdList,
		ERHIFeatureLevel::Type FeatureLevel,
		EVTProducePageFlags Flags,
		const FVirtualTextureProducerHandle& ProducerHandle,
		uint8 LayerMask,
		uint8 vLevel,
		uint64 vAddress,
		uint64 RequestHandle,
		const FVTProduceTargetLayer* TargetLayers) override
	{
		if (!TargetLayers || !TargetLayers[0].PooledRenderTarget)
		{
			return nullptr;
		}

		FNTCVirtualTextureFinalizer::FTileEntry Entry;
		Entry.Target = TargetLayers[0];
		Entry.VAddress = vAddress;
		Entry.VLevel = vLevel;
		Finalizer.AddTile(Entry);
		return &Finalizer;
	}

private:
	FNTCVTShaderConstants Constants;
	FNTCVTPageRequestGate RequestGate;
	FNTCVirtualTextureFinalizer Finalizer;
	uint32 LastRequestFrameNumber = MAX_uint32;
};

/**
 * FVirtualTexture2DResource 子类：
 * 在 UE 主 D3D12 设备上创建并持有 PF_B4G4R4A4 Latent Texture2DArray + INT8 Weights ByteAddressBuffer，
 * 并注册 FNTCVirtualTextureProducer 到 UE 原生 Virtual Texture 系统。
 */
class FNTCVirtualTextureResource : public FVirtualTexture2DResource
{
public:
	FNTCVirtualTextureResource(
		const UNTCVirtualTextureLayer* InOwner,
		FNTCVTParsedPayload&& InPayload,
		int32 InSlotIndex,
		uint32 InTileSize,
		uint32 InTileBorderSize,
		bool bInWrapBorder)
		: Payload(MoveTemp(InPayload))
		, SlotIndex(InSlotIndex)
		, TileSize(InTileSize)
		, TileBorderSize(InTileBorderSize)
		, bWrapBorder(bInWrapBorder)
	{
		TextureName = InOwner->GetFName();
		PackageName = InOwner->GetOutermost()->GetFName();

		const FNTCVTTextureSlotMeta& SlotMeta = Payload.Slots[SlotIndex];
		bSRGB = SlotMeta.bSRGB;
		FirstChannel = SlotMeta.FirstChannel;
		NumChannels = SlotMeta.NumChannels;
		// M0：采用未压缩 PF_B8G8R8A8 物理池建立无压缩画质基准（PA3）。
		Format = PF_B8G8R8A8;

		NumTilesX = FMath::DivideAndRoundUp(static_cast<uint32>(FMath::Max(Payload.ImageWidth, 1)), TileSize);
		NumTilesY = FMath::DivideAndRoundUp(static_cast<uint32>(FMath::Max(Payload.ImageHeight, 1)), TileSize);
		MaxLevel = FMath::CeilLogTwo(FMath::Max(NumTilesX, NumTilesY));
	}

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
		SamplerInit.AddressU = bWrapBorder ? AM_Wrap : AM_Clamp;
		SamplerInit.AddressV = bWrapBorder ? AM_Wrap : AM_Clamp;
		SamplerStateRHI = GetOrCreateSamplerState(SamplerInit);

		// 1. 在 UE 主 D3D12 设备上创建 PF_B4G4R4A4 Latent Texture2DArray 并上传全部 Mip/Layer。
		const FRHITextureCreateDesc LatentDesc = FRHITextureCreateDesc::Create2DArray(
			TEXT("NTC.VT.LatentGrid"),
			Payload.LatentWidth,
			Payload.LatentHeight,
			Payload.LatentArraySize,
			PF_B4G4R4A4)
			.SetNumMips(Payload.LatentMipLevels)
			.SetFlags(ETextureCreateFlags::ShaderResource);

		LatentTextureRHI = RHICmdList.CreateTexture(LatentDesc);
		// UE 5.8 中 LockTexture/UnlockTexture 定义在 FRHICommandListImmediate 上，InitRHI 运行于渲染线程可直接获取立即命令列表。
		FRHICommandListImmediate& ImmCmdList = FRHICommandListImmediate::Get();
		for (const FNTCVTLatentSlice& Slice : Payload.LatentSlices)
		{
			const FRHILockTextureArgs LockArgs = FRHILockTextureArgs::Lock2DArray(
				LatentTextureRHI,
				static_cast<uint32>(Slice.ArrayLayer),
				static_cast<uint32>(Slice.MipLevel),
				RLM_WriteOnly,
				/*bLockWithinMiptail=*/false);
			const FRHILockTextureResult LockResult = ImmCmdList.LockTexture(LockArgs);
			if (LockResult.Data)
			{
				const int32 RowBytes = Slice.Width * kBgra4BytesPerPixel;
				for (int32 Row = 0; Row < Slice.Height; ++Row)
				{
					const int64 SrcOffset = static_cast<int64>(Row) * Slice.RowPitch;
					if (SrcOffset + RowBytes <= Slice.Bytes.Num())
					{
						FMemory::Memcpy(
							static_cast<uint8*>(LockResult.Data) + static_cast<int64>(Row) * LockResult.Stride,
							Slice.Bytes.GetData() + SrcOffset,
							RowBytes);
					}
				}
				ImmCmdList.UnlockTexture(LockArgs);
			}
		}

		LatentSRV = RHICmdList.CreateShaderResourceView(
			LatentTextureRHI,
			FRHIViewDesc::CreateTextureSRV().SetDimensionFromTexture(LatentTextureRHI));

		// 2. 创建并上传 INT8 MLP 权重 ByteAddressBuffer。
		const FRHIBufferCreateDesc WeightsDesc = FRHIBufferCreateDesc::CreateByteAddress(
			TEXT("NTC.VT.Weights"),
			static_cast<uint32>(Payload.WeightsBytes.Num()),
			4)
			.AddUsage(EBufferUsageFlags::ShaderResource | EBufferUsageFlags::Static)
			.SetInitialState(ERHIAccess::SRVMask);

		WeightsBufferRHI = RHICmdList.CreateBuffer(WeightsDesc);
		if (void* MappedWeights = RHICmdList.LockBuffer(WeightsBufferRHI, 0, Payload.WeightsBytes.Num(), RLM_WriteOnly))
		{
			FMemory::Memcpy(MappedWeights, Payload.WeightsBytes.GetData(), Payload.WeightsBytes.Num());
			RHICmdList.UnlockBuffer(WeightsBufferRHI);
		}

		WeightsSRV = RHICmdList.CreateShaderResourceView(
			WeightsBufferRHI,
			FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Raw));

		// 上传完成后立刻释放 CPU 侧中间字节，避免双份 RAM 驻留。
		Payload.LatentSlices.Empty();
		Payload.WeightsBytes.Empty();

		// 3. 注册 UE 原生 VT Producer。
		FVTProducerDescription ProducerDesc;
		ProducerDesc.Name = TextureName;
		ProducerDesc.FullNameHash = GetTypeHash(TextureName);
		ProducerDesc.bContinuousUpdate = false;
		ProducerDesc.bPersistentHighestMip = true;
		ProducerDesc.Dimensions = 2;
		ProducerDesc.TileSize = TileSize;
		ProducerDesc.TileBorderSize = TileBorderSize;
		ProducerDesc.BlockWidthInTiles = NumTilesX;
		ProducerDesc.BlockHeightInTiles = NumTilesY;
		ProducerDesc.DepthInTiles = 1u;
		ProducerDesc.MaxLevel = MaxLevel;
		ProducerDesc.NumTextureLayers = 1;
		ProducerDesc.NumPhysicalGroups = 1;
		ProducerDesc.LayerFormat[0] = Format;
		ProducerDesc.LayerFallbackColor[0] = FLinearColor::Black;
		ProducerDesc.bIsLayerSRGB[0] = bSRGB;
		ProducerDesc.Priority = EVTProducerPriority::Normal;

		FNTCVirtualTextureProducer* Producer = new FNTCVirtualTextureProducer(
			ProducerDesc,
			Payload.Constants,
			LatentSRV,
			WeightsSRV,
			FirstChannel,
			NumChannels,
			bWrapBorder,
			bSRGB,
			Payload.LatentMipLevels);

		ProducerHandle = GetRendererModule().RegisterVirtualTextureProducer(RHICmdList, ProducerDesc, Producer);
	}

	virtual void ReleaseRHI() override
	{
		FVirtualTexture2DResource::ReleaseRHI();
		LatentSRV.SafeRelease();
		LatentTextureRHI.SafeRelease();
		WeightsSRV.SafeRelease();
		WeightsBufferRHI.SafeRelease();
	}

private:
	FNTCVTParsedPayload Payload;
	int32 SlotIndex = 0;
	int32 FirstChannel = 0;
	int32 NumChannels = 3;
	EPixelFormat Format = PF_B8G8R8A8;
	uint32 TileSize = 128;
	uint32 TileBorderSize = 4;
	uint32 NumTilesX = 1;
	uint32 NumTilesY = 1;
	uint32 MaxLevel = 0;
	bool bWrapBorder = true;

	FTextureRHIRef LatentTextureRHI;
	FShaderResourceViewRHIRef LatentSRV;
	FBufferRHIRef WeightsBufferRHI;
	FShaderResourceViewRHIRef WeightsSRV;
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

FTextureResource* UNTCVirtualTextureLayer::CreateResource()
{
	const FNTCVTCapabilitySnapshot Snapshot = CaptureRuntimeCapabilities(this);
	const FNTCVTCapabilityResult Policy = FNTCVTCapabilityPolicy::Evaluate(Snapshot);

	const TCHAR* ActiveRHI = GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None");
	if (Policy.Decision == ENTCVTFallbackDecision::FallbackToSourceSVT)
	{
		// PA5：不直接复用 FallbackSourceVT->CreateResource()（避免跨 UTexture 共享 FTextureResource 所有权引发 GC/重载悬空），
		// 返回 nullptr 并记录明确回退日志，由上层材质绑定切换至 FallbackSourceVT。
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

	TArray<uint8> PayloadBytes;
	if (!TextureSet->CopyCompressedPayload(PayloadBytes))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource failed to copy .ntc payload from %s"),
			*GetName(), *TextureSet->GetName());
		return nullptr;
	}

	FNTCVTParsedPayload Parsed;
	FString LoadError;
	if (!NTCVTLoadPayloadForGPU(PayloadBytes, Parsed, LoadError))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=LoadPayload %s"), *GetName(), *LoadError);
		return nullptr;
	}

	if (!Parsed.Slots.IsValidIndex(SlotIndex))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource SlotIndex=%d out of range [0..%d)"),
			*GetName(), SlotIndex, Parsed.Slots.Num());
		return nullptr;
	}

	CachedWidth = Parsed.ImageWidth;
	CachedHeight = Parsed.ImageHeight;
	SRGB = Parsed.Slots[SlotIndex].bSRGB;

	const uint32 FinalTileSize = FVirtualTextureBuildSettings::ClampAndAlignTileSize(TileSize);
	const uint32 FinalBorderSize = FVirtualTextureBuildSettings::ClampAndAlignTileBorderSize(TileBorderSize);

	UE_LOG(LogNTCVT, Display,
		TEXT("Asset=%s Phase=CreateResource Slot=%d (%s) %dx%d Mips=%d Latent=%dx%dx%d(%d mips) Tile=%u+%u sRGB=%d"),
		*GetName(),
		SlotIndex,
		*Parsed.Slots[SlotIndex].Name,
		Parsed.ImageWidth,
		Parsed.ImageHeight,
		Parsed.ImageMips,
		Parsed.LatentWidth,
		Parsed.LatentHeight,
		Parsed.LatentArraySize,
		Parsed.LatentMipLevels,
		FinalTileSize,
		FinalBorderSize,
		SRGB ? 1 : 0);

	return new FNTCVirtualTextureResource(
		this,
		MoveTemp(Parsed),
		SlotIndex,
		FinalTileSize,
		FinalBorderSize,
		bWrapBorder);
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
	Super::PostEditChangeProperty(PropertyChangedEvent);
	UpdateResource();
}
#endif
