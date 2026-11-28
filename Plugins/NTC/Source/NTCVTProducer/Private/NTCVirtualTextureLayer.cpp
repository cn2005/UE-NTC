// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVirtualTextureLayer.h"

#include "Engine/Texture2D.h"
#include "EngineModule.h"
#include "GlobalShader.h"
#include "NTCPageDecompressShader.h"
#include "NTCSemantic.h"
#include "NTCSubsystem.h"
#include "NTCTextureSet.h"
#include "NTCVTLayerLayout.h"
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
#include "VT/CopyCompressShader.h"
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

bool IsSlotNormalSemantic(const FNTCVTTextureSlotMeta& Slot)
{
	ENTCChannelSemantic Parsed = ENTCChannelSemantic::Albedo;
	return NTCTryParseSemantic(Slot.Name, Parsed) && Parsed == ENTCChannelSemantic::Normal;
}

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
	FVTProducerDescription ProducerDesc;
	FNTCVTShaderConstants Constants;
	FShaderResourceViewRHIRef LatentSRV;
	FShaderResourceViewRHIRef WeightsSRV;
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;
	int32 LatentMipCount = 1;
};

BEGIN_SHADER_PARAMETER_STRUCT(FNTCVTCopyCompressedTileParameters, )
	RDG_TEXTURE_ACCESS(Input, ERHIAccess::CopySrc)
	RDG_TEXTURE_ACCESS(Output, ERHIAccess::CopyDest)
END_SHADER_PARAMETER_STRUCT()

/**
 * 方案 A M1 终结器：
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

	explicit FNTCVirtualTextureFinalizer(const FNTCVTSharedProducerInitDesc& InInit)
		: ProducerDesc(InInit.ProducerDesc)
		, Constants(InInit.Constants)
		, LatentSRV(InInit.LatentSRV)
		, WeightsSRV(InInit.WeightsSRV)
		, Layers(InInit.Layers)
		, bWrapBorder(InInit.bWrapBorder)
		, bUseBlockCompression(InInit.bUseBlockCompression)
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
			return;
		}

		FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
		TShaderMapRef<FNTCPageDecompressCS> DecompressCS(GlobalShaderMap);
		FRHISamplerState* LatentSampler = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI();
		FRHISamplerState* CompressSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();

		// 1x1 瞬态 Dummy UAV 供未激活图层槽位绑定（避免空 UAV 绑定校验失败）。
		const FRDGTextureDesc DummyDesc = FRDGTextureDesc::Create2D(
			FIntPoint(1, 1),
			PF_R8G8B8A8,
			FClearValueBinding::None,
			ETextureCreateFlags::UAV);
		FRDGTextureRef DummyTexture = GraphBuilder.CreateTexture(DummyDesc, TEXT("NTC.VT.DummyLayer"));
		FRDGTextureUAVRef DummyUAV = GraphBuilder.CreateUAV(DummyTexture);

		const int32 NumLayers = FMath::Min(Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);

		for (const FTileEntry& Tile : TilesToRender)
		{
			const uint8 ActiveMask = FNTCVTLayerLayout::ClampLayerMask(NumLayers, Tile.LayerMask);
			if (ActiveMask == 0u)
			{
				continue;
			}

			FNTCVTPageCoordInput CoordInput;
			CoordInput.VAddress = Tile.VAddress;
			CoordInput.VLevel = Tile.VLevel;
			CoordInput.TileSize = static_cast<int32>(ProducerDesc.TileSize);
			CoordInput.BorderSize = static_cast<int32>(ProducerDesc.TileBorderSize);
			const FNTCVTPageRect SrcRect = FNTCVTPageMath::ComputePageSourceRect(CoordInput);

			// 为本页准备最多 8 层的 Pass 1 输出目标（BCn 模式写 136x136 瞬态纹理，BGRA8 模式直写物理池）。
			FRDGTextureRef ScratchTextures[FNTCVTLayerLayout::MaxLayersPerProducer] = {};
			FRDGTextureUAVRef OutputUAVs[FNTCVTLayerLayout::MaxLayersPerProducer] = {};
			FIntVector4 LayerChannelDescs[FNTCVTLayerLayout::MaxLayersPerProducer];
			FIntVector4 LayerDestOrigins[FNTCVTLayerLayout::MaxLayersPerProducer];
			bool bAnyLayerEnabled = false;

			for (int32 LayerIdx = 0; LayerIdx < FNTCVTLayerLayout::MaxLayersPerProducer; ++LayerIdx)
			{
				OutputUAVs[LayerIdx] = DummyUAV;
				LayerChannelDescs[LayerIdx] = FIntVector4::ZeroValue;
				LayerDestOrigins[LayerIdx] = FIntVector4::ZeroValue;

				if (LayerIdx >= NumLayers || (ActiveMask & (1u << LayerIdx)) == 0u)
				{
					continue;
				}
				IPooledRenderTarget* DestRT = Tile.Targets[LayerIdx].PooledRenderTarget;
				if (!DestRT)
				{
					continue;
				}

				const FNTCVTLayerRuntimeDesc& LayerDesc = Layers[LayerIdx];
				const bool bNeedsCompression = bUseBlockCompression && IsBlockCompressedFormat(LayerDesc.PhysicalFormat);
				if (bNeedsCompression)
				{
					const FRDGTextureDesc ScratchDesc = FRDGTextureDesc::Create2D(
						FIntPoint(SrcRect.Width, SrcRect.Height),
						PF_R8G8B8A8,
						FClearValueBinding::None,
						ETextureCreateFlags::ShaderResource | ETextureCreateFlags::UAV);
					ScratchTextures[LayerIdx] = GraphBuilder.CreateTexture(ScratchDesc, TEXT("NTC.VT.PageScratch"));
					OutputUAVs[LayerIdx] = GraphBuilder.CreateUAV(ScratchTextures[LayerIdx]);
					LayerDestOrigins[LayerIdx] = FIntVector4::ZeroValue;
				}
				else
				{
					FRDGTextureRef DestTex = GraphBuilder.RegisterExternalTexture(DestRT, ERDGTextureFlags::None);
					OutputUAVs[LayerIdx] = GraphBuilder.CreateUAV(FRDGTextureUAVDesc(DestTex, 0, PF_B8G8R8A8));
					const FIntPoint DestOrigin = FNTCVTPageMath::ComputePhysicalDestOrigin(
						FIntPoint(Tile.Targets[LayerIdx].pPageLocation.X, Tile.Targets[LayerIdx].pPageLocation.Y),
						CoordInput.TileSize,
						CoordInput.BorderSize);
					LayerDestOrigins[LayerIdx] = FIntVector4(DestOrigin.X, DestOrigin.Y, 0, 0);
				}

				// 若目标物理池为 sRGB（如 Albedo BC7 sRGB），保持 NTC 存储的 sRGB 编码值写入，由硬件采样时自动解码。
				const int32 ConvertToLinear = LayerDesc.bSRGB ? 0 : 1;
				LayerChannelDescs[LayerIdx] = FIntVector4(LayerDesc.FirstChannel, LayerDesc.NumChannels, ConvertToLinear, 1);
				bAnyLayerEnabled = true;
			}

			if (!bAnyLayerEnabled)
			{
				continue;
			}

			// Pass 1：单次 MLP 推理输出全部激活图层。
			FNTCPageDecompressCS::FParameters* DecompressParams = GraphBuilder.AllocParameters<FNTCPageDecompressCS::FParameters>();
			DecompressParams->LatentTexture = LatentSRV;
			DecompressParams->LatentSampler = LatentSampler;
			DecompressParams->WeightsBuffer = WeightsSRV;
			DecompressParams->OutputLayer0 = OutputUAVs[0];
			DecompressParams->OutputLayer1 = OutputUAVs[1];
			DecompressParams->OutputLayer2 = OutputUAVs[2];
			DecompressParams->OutputLayer3 = OutputUAVs[3];
			DecompressParams->OutputLayer4 = OutputUAVs[4];
			DecompressParams->OutputLayer5 = OutputUAVs[5];
			DecompressParams->OutputLayer6 = OutputUAVs[6];
			DecompressParams->OutputLayer7 = OutputUAVs[7];

			for (int32 Mip = 0; Mip < kMaxNtcColorMips; ++Mip)
			{
				DecompressParams->ColorMips[Mip] = Constants.ColorMips[Mip];
			}
			DecompressParams->NetworkWeightOffsets = Constants.NetworkWeightOffsets;
			DecompressParams->NetworkBiasOffsets = Constants.NetworkBiasOffsets;
			DecompressParams->NetworkScaleOffsets = Constants.NetworkScaleOffsets;
			DecompressParams->ImageWidth = Constants.ImageWidth;
			DecompressParams->ImageHeight = Constants.ImageHeight;
			DecompressParams->ImageMips = Constants.ImageMips;
			DecompressParams->ValidChannelMask = Constants.ValidChannelMask;
			DecompressParams->ChannelColorSpaces = Constants.ChannelColorSpaces;

			DecompressParams->PageOrigin = FIntPoint(SrcRect.Left, SrcRect.Top);
			DecompressParams->PageSize = FIntPoint(SrcRect.Width, SrcRect.Height);
			DecompressParams->TileSize = CoordInput.TileSize;
			DecompressParams->MipLevel = static_cast<int32>(Tile.VLevel);
			DecompressParams->WrapBorder = bWrapBorder ? 1 : 0;

			for (int32 LayerIdx = 0; LayerIdx < FNTCVTLayerLayout::MaxLayersPerProducer; ++LayerIdx)
			{
				DecompressParams->LayerChannelDesc[LayerIdx] = LayerChannelDescs[LayerIdx];
				DecompressParams->LayerDestOrigin[LayerIdx] = LayerDestOrigins[LayerIdx];
			}

			const FIntVector DecompressGroups = FComputeShaderUtils::GetGroupCount(
				FIntPoint(SrcRect.Width, SrcRect.Height),
				FNTCPageDecompressCS::ThreadGroupSize);

			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("NTC.VT.PageDecompressMulti(Mip=%d,Mask=0x%02X)", Tile.VLevel, ActiveMask),
				DecompressCS,
				DecompressParams,
				DecompressGroups);

			// Pass 2：对启用 BCn 的激活图层，复用 UE 5.8 内建 FCopyCompressCS 编码写入物理池。
			if (!bUseBlockCompression)
			{
				continue;
			}

			const FIntPoint BlockExtent(SrcRect.Width / 4, SrcRect.Height / 4);
			const FIntVector CompressGroups = FComputeShaderUtils::GetGroupCount(BlockExtent, FCopyCompressCS::GroupSize);

			for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
			{
				FRDGTextureRef ScratchTex = ScratchTextures[LayerIdx];
				if (!ScratchTex)
				{
					continue;
				}
				IPooledRenderTarget* DestRT = Tile.Targets[LayerIdx].PooledRenderTarget;
				const EPixelFormat DestFormat = Layers[LayerIdx].PhysicalFormat;
				const int32 CompressionPermutation = FCopyCompressCS::GetCompressionPermutation(DestFormat);
				if (CompressionPermutation <= 0)
				{
					continue;
				}

				const EPixelFormat AliasFormat = FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(DestFormat);
				const bool bIs64BitBlock = FNTCVTLayerLayout::Is64BitBlockFormat(DestFormat);
				const bool bDirectAliasing = GRHISupportsUAVFormatAliasing;

				const FIntPoint DestOrigin = FNTCVTPageMath::ComputePhysicalDestOrigin(
					FIntPoint(Tile.Targets[LayerIdx].pPageLocation.X, Tile.Targets[LayerIdx].pPageLocation.Y),
					CoordInput.TileSize,
					CoordInput.BorderSize);

				FRDGTextureRef CompressTarget = nullptr;
				if (bDirectAliasing)
				{
					CompressTarget = GraphBuilder.RegisterExternalTexture(DestRT, ERDGTextureFlags::None);
				}
				else
				{
					const FRDGTextureDesc TempAliasDesc = FRDGTextureDesc::Create2D(
						BlockExtent,
						AliasFormat,
						FClearValueBinding::None,
						ETextureCreateFlags::ShaderResource | ETextureCreateFlags::UAV);
					CompressTarget = GraphBuilder.CreateTexture(TempAliasDesc, TEXT("NTC.VT.CompressTemp"));
				}

				FCopyCompressCS::FPermutationDomain PermutationVector;
				PermutationVector.Set<FCopyCompressCS::FSourceTextureSelector>(false);
				PermutationVector.Set<FCopyCompressCS::FDestSrgb>(false);
				PermutationVector.Set<FCopyCompressCS::FCompressionFormatDim>(CompressionPermutation);
				TShaderMapRef<FCopyCompressCS> CompressCS(GlobalShaderMap, PermutationVector);

				FCopyCompressCS::FParameters* CompressParams = GraphBuilder.AllocParameters<FCopyCompressCS::FParameters>();
				CompressParams->SourceTextureA = nullptr;
				CompressParams->SourceTextureB = GraphBuilder.CreateSRV(FRDGTextureSRVDesc(ScratchTex));
				CompressParams->TextureSampler = CompressSampler;
				CompressParams->DestTexture = nullptr;
				CompressParams->DestCompressTexture_64bit = bIs64BitBlock
					? GraphBuilder.CreateUAV(FRDGTextureUAVDesc(CompressTarget, 0, PF_R32G32_UINT))
					: nullptr;
				CompressParams->DestCompressTexture_128bit = bIs64BitBlock
					? nullptr
					: GraphBuilder.CreateUAV(FRDGTextureUAVDesc(CompressTarget, 0, PF_R32G32B32A32_UINT));
				CompressParams->SourceUV = FVector2f(0.0f, 0.0f);
				CompressParams->TexelSize = FVector2f(1.0f / static_cast<float>(SrcRect.Width), 1.0f / static_cast<float>(SrcRect.Height));
				// 与 VirtualTextureAdapter.cpp:225 对齐：4.0f 为每个 BCn 4x4 块的像素步长，0.5f 为双线性采样像素中心偏移。
				CompressParams->TexelOffsets = FVector2f(4.0f, 0.5f);
				CompressParams->DestRect = bDirectAliasing
					? FIntVector4(DestOrigin.X, DestOrigin.Y, DestOrigin.X + SrcRect.Width, DestOrigin.Y + SrcRect.Height) / 4
					: FIntVector4(0, 0, BlockExtent.X, BlockExtent.Y);

				FComputeShaderUtils::AddPass(
					GraphBuilder,
					RDG_EVENT_NAME("NTC.VT.CompressBCn(Layer=%d,Fmt=%s)", LayerIdx, GPixelFormats[DestFormat].Name),
					CompressCS,
					CompressParams,
					CompressGroups);

				if (!bDirectAliasing)
				{
					FRDGTextureRef PoolTexture = GraphBuilder.RegisterExternalTexture(DestRT, ERDGTextureFlags::None);
					FNTCVTCopyCompressedTileParameters* CopyParams = GraphBuilder.AllocParameters<FNTCVTCopyCompressedTileParameters>();
					CopyParams->Input = CompressTarget;
					CopyParams->Output = PoolTexture;

					// 非 UAV Aliasing 回退路径：CompressTarget 以 4x4 块为单位（PF_R32G32*_UINT），Size 必须以块尺寸传入（见 VirtualTextureAdapter.cpp:263-264）。
					FRHICopyTextureInfo CopyInfo;
					CopyInfo.SourcePosition = FIntVector::ZeroValue;
					CopyInfo.DestPosition = FIntVector(DestOrigin.X, DestOrigin.Y, 0);
					CopyInfo.Size = FIntVector(BlockExtent.X, BlockExtent.Y, 1);

					GraphBuilder.AddPass(
						RDG_EVENT_NAME("NTC.VT.CopyCompressedTile(Layer=%d)", LayerIdx),
						CopyParams,
						ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
						[CompressTarget, PoolTexture, CopyInfo](FRDGAsyncTask, FRHICommandList& RHICmdList)
						{
							RHICmdList.CopyTexture(CompressTarget->GetRHI(), PoolTexture->GetRHI(), CopyInfo);
						});
				}
			}
		}

		TilesToRender.Reset();
	}

private:
	FVTProducerDescription ProducerDesc;
	FNTCVTShaderConstants Constants;
	FShaderResourceViewRHIRef LatentSRV;
	FShaderResourceViewRHIRef WeightsSRV;
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;
	TArray<FTileEntry> TilesToRender;
};

/**
 * 方案 A 多图层共享 VT Producer（实现 IVirtualTexture）。
 */
class FNTCVirtualTextureProducer : public IVirtualTexture
{
public:
	explicit FNTCVirtualTextureProducer(const FNTCVTSharedProducerInitDesc& InInit)
		: Constants(InInit.Constants)
		, NumLayers(FMath::Min(InInit.Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer))
		, Finalizer(InInit)
	{
		RequestGate.Initialize(InInit.ProducerDesc.MaxLevel, FNTCVTProducerModule::GetMaxPagesPerFrame());
		for (int32 Mip = 0; Mip < InInit.LatentMipCount; ++Mip)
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

private:
	FNTCVTShaderConstants Constants;
	int32 NumLayers = 1;
	FNTCVTPageRequestGate RequestGate;
	FNTCVirtualTextureFinalizer Finalizer;
	uint32 LastRequestFrameNumber = MAX_uint32;
};

/**
 * 共享多图层 Producer 键与引用计数条目（仅在 Render Thread 读写，确保多槽共享同一份 Latent/Weights 与 ProducerHandle）。
 */
struct FNTCVTSharedProducerKey
{
	TWeakObjectPtr<const UNTCTextureSet> TextureSet;
	// 将源签名哈希与载荷字节数纳入 Key，确保原位重训/热重载 .ntc 时自动失效旧 GPU Latent/Weights。
	uint32 PayloadSignatureHash = 0;
	int64 PayloadSize = 0;
	uint32 TileSize = 128;
	uint32 TileBorderSize = 4;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;

	bool operator==(const FNTCVTSharedProducerKey& Other) const
	{
		return TextureSet == Other.TextureSet
			&& PayloadSignatureHash == Other.PayloadSignatureHash
			&& PayloadSize == Other.PayloadSize
			&& TileSize == Other.TileSize
			&& TileBorderSize == Other.TileBorderSize
			&& bWrapBorder == Other.bWrapBorder
			&& bUseBlockCompression == Other.bUseBlockCompression;
	}
};

uint32 GetTypeHash(const FNTCVTSharedProducerKey& Key)
{
	uint32 Hash = ::GetTypeHash(Key.TextureSet);
	Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSignatureHash));
	Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSize));
	Hash = HashCombine(Hash, ::GetTypeHash(Key.TileSize));
	Hash = HashCombine(Hash, ::GetTypeHash(Key.TileBorderSize));
	Hash = HashCombine(Hash, ::GetTypeHash(Key.bWrapBorder));
	Hash = HashCombine(Hash, ::GetTypeHash(Key.bUseBlockCompression));
	return Hash;
}

struct FNTCVTSharedProducerEntry
{
	FVirtualTextureProducerHandle ProducerHandle;
	FTextureRHIRef LatentTextureRHI;
	FShaderResourceViewRHIRef LatentSRV;
	FBufferRHIRef WeightsBufferRHI;
	FShaderResourceViewRHIRef WeightsSRV;
	int32 RefCount = 0;
};

class FNTCVTSharedProducerRegistry
{
public:
	static FNTCVTSharedProducerRegistry& Get()
	{
		static FNTCVTSharedProducerRegistry Instance;
		return Instance;
	}

	FVirtualTextureProducerHandle AcquireOrCreate(
		FRHICommandListBase& RHICmdList,
		const FNTCVTSharedProducerKey& Key,
		const FName ProducerName,
		FNTCVTParsedPayload& InOutPayload,
		const TArray<FNTCVTLayerRuntimeDesc>& Layers,
		uint32 NumTilesX,
		uint32 NumTilesY,
		uint32 MaxLevel)
	{
		check(IsInRenderingThread());

		if (TSharedPtr<FNTCVTSharedProducerEntry>* Existing = Entries.Find(Key))
		{
			(*Existing)->RefCount += 1;
			return (*Existing)->ProducerHandle;
		}

		TSharedPtr<FNTCVTSharedProducerEntry> Entry = MakeShared<FNTCVTSharedProducerEntry>();
		Entry->RefCount = 1;

		// 1. 在 UE 主 D3D12 设备上创建 PF_B4G4R4A4 Latent Texture2DArray 并上传全部 Mip/Layer。
		const FRHITextureCreateDesc LatentDesc = FRHITextureCreateDesc::Create2DArray(
			TEXT("NTC.VT.LatentGrid"),
			InOutPayload.LatentWidth,
			InOutPayload.LatentHeight,
			InOutPayload.LatentArraySize,
			PF_B4G4R4A4)
			.SetNumMips(InOutPayload.LatentMipLevels)
			.SetFlags(ETextureCreateFlags::ShaderResource);

		Entry->LatentTextureRHI = RHICmdList.CreateTexture(LatentDesc);
		// UE 5.8 中 LockTexture/UnlockTexture 定义在 FRHICommandListImmediate 上，InitRHI 运行于渲染线程可直接获取立即命令列表。
		FRHICommandListImmediate& ImmCmdList = FRHICommandListImmediate::Get();
		for (const FNTCVTLatentSlice& Slice : InOutPayload.LatentSlices)
		{
			const FRHILockTextureArgs LockArgs = FRHILockTextureArgs::Lock2DArray(
				Entry->LatentTextureRHI,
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

		Entry->LatentSRV = RHICmdList.CreateShaderResourceView(
			Entry->LatentTextureRHI,
			FRHIViewDesc::CreateTextureSRV().SetDimensionFromTexture(Entry->LatentTextureRHI));

		// 2. 创建并上传 INT8 MLP 权重 ByteAddressBuffer。
		const FRHIBufferCreateDesc WeightsDesc = FRHIBufferCreateDesc::CreateByteAddress(
			TEXT("NTC.VT.Weights"),
			static_cast<uint32>(InOutPayload.WeightsBytes.Num()),
			4)
			.AddUsage(EBufferUsageFlags::ShaderResource | EBufferUsageFlags::Static)
			.SetInitialState(ERHIAccess::SRVMask);

		Entry->WeightsBufferRHI = RHICmdList.CreateBuffer(WeightsDesc);
		if (void* MappedWeights = RHICmdList.LockBuffer(Entry->WeightsBufferRHI, 0, InOutPayload.WeightsBytes.Num(), RLM_WriteOnly))
		{
			FMemory::Memcpy(MappedWeights, InOutPayload.WeightsBytes.GetData(), InOutPayload.WeightsBytes.Num());
			RHICmdList.UnlockBuffer(Entry->WeightsBufferRHI);
		}

		Entry->WeightsSRV = RHICmdList.CreateShaderResourceView(
			Entry->WeightsBufferRHI,
			FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Raw));

		// 3. 注册单个多图层 Producer（NumPhysicalGroups=1，所有槽位同物理组同步缺页、同步淘汰）。
		const int32 NumLayers = FMath::Min(Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);

		FVTProducerDescription ProducerDesc;
		ProducerDesc.Name = ProducerName;
		ProducerDesc.FullNameHash = GetTypeHash(ProducerName);
		ProducerDesc.bContinuousUpdate = false;
		ProducerDesc.bPersistentHighestMip = true;
		ProducerDesc.Dimensions = 2;
		ProducerDesc.TileSize = Key.TileSize;
		ProducerDesc.TileBorderSize = Key.TileBorderSize;
		ProducerDesc.BlockWidthInTiles = NumTilesX;
		ProducerDesc.BlockHeightInTiles = NumTilesY;
		ProducerDesc.DepthInTiles = 1u;
		ProducerDesc.MaxLevel = MaxLevel;
		ProducerDesc.NumTextureLayers = NumLayers;
		ProducerDesc.NumPhysicalGroups = 1;
		for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
		{
			ProducerDesc.LayerFormat[LayerIdx] = Layers[LayerIdx].PhysicalFormat;
			ProducerDesc.LayerFallbackColor[LayerIdx] = Layers[LayerIdx].bIsNormal
				? FLinearColor(0.5f, 0.5f, 1.0f, 1.0f)
				: FLinearColor::Black;
			ProducerDesc.bIsLayerSRGB[LayerIdx] = Layers[LayerIdx].bSRGB;
			ProducerDesc.PhysicalGroupIndex[LayerIdx] = 0;
		}
		ProducerDesc.Priority = EVTProducerPriority::Normal;

		FNTCVTSharedProducerInitDesc InitDesc;
		InitDesc.ProducerDesc = ProducerDesc;
		InitDesc.Constants = InOutPayload.Constants;
		InitDesc.LatentSRV = Entry->LatentSRV;
		InitDesc.WeightsSRV = Entry->WeightsSRV;
		InitDesc.Layers = Layers;
		InitDesc.bWrapBorder = Key.bWrapBorder;
		InitDesc.bUseBlockCompression = Key.bUseBlockCompression;
		InitDesc.LatentMipCount = InOutPayload.LatentMipLevels;

		FNTCVirtualTextureProducer* Producer = new FNTCVirtualTextureProducer(InitDesc);
		Entry->ProducerHandle = GetRendererModule().RegisterVirtualTextureProducer(RHICmdList, ProducerDesc, Producer);

		Entries.Add(Key, Entry);
		return Entry->ProducerHandle;
	}

	void Release(const FNTCVTSharedProducerKey& Key)
	{
		check(IsInRenderingThread());

		TSharedPtr<FNTCVTSharedProducerEntry>* Found = Entries.Find(Key);
		if (!Found)
		{
			return;
		}

		TSharedPtr<FNTCVTSharedProducerEntry> Entry = *Found;
		Entry->RefCount -= 1;
		if (Entry->RefCount <= 0)
		{
			if (Entry->ProducerHandle.IsValid())
			{
				GetRendererModule().ReleaseVirtualTextureProducer(Entry->ProducerHandle);
				Entry->ProducerHandle = FVirtualTextureProducerHandle();
			}
			Entry->LatentSRV.SafeRelease();
			Entry->LatentTextureRHI.SafeRelease();
			Entry->WeightsSRV.SafeRelease();
			Entry->WeightsBufferRHI.SafeRelease();
			Entries.Remove(Key);
		}
	}

private:
	TMap<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry>> Entries;
};

/**
 * FVirtualTexture2DResource 子类（M1）：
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
		TArray<FNTCVTLayerRuntimeDesc>&& InLayers,
		int32 InSlotIndex,
		uint32 InTileSize,
		uint32 InTileBorderSize,
		bool bInWrapBorder,
		bool bInUseBlockCompression)
		: Payload(MoveTemp(InPayload))
		, Layers(MoveTemp(InLayers))
		, SlotIndex(InSlotIndex)
		, TileSize(InTileSize)
		, TileBorderSize(InTileBorderSize)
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

		ProducerHandle = FNTCVTSharedProducerRegistry::Get().AcquireOrCreate(
			RHICmdList,
			SharedKey,
			ProducerName,
			Payload,
			Layers,
			NumTilesX,
			NumTilesY,
			MaxLevel);
		bAcquiredSharedProducer = ProducerHandle.IsValid();

		// 上传/复用完成后立刻释放 CPU 侧中间字节，避免双份 RAM 驻留。
		Payload.LatentSlices.Empty();
		Payload.WeightsBytes.Empty();
	}

	virtual void ReleaseRHI() override
	{
		// 关键生命周期保护：ProducerHandle 由 FNTCVTSharedProducerRegistry 引用计数托管，
		// 先清空本 Resource 上的副本再调基类 ReleaseRHI()，避免单槽销毁提前释放共享 Producer。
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
	TArray<FNTCVTLayerRuntimeDesc> Layers;
	int32 SlotIndex = 0;
	EPixelFormat Format = PF_BC7;
	uint32 TileSize = 128;
	uint32 TileBorderSize = 4;
	uint32 NumTilesX = 1;
	uint32 NumTilesY = 1;
	uint32 MaxLevel = 0;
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
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=CreateResource RHI=%s failed to copy .ntc payload from %s"),
			*GetName(), ActiveRHI, *TextureSet->GetName());
		return nullptr;
	}

	FNTCVTParsedPayload Parsed;
	FString LoadError;
	if (!NTCVTLoadPayloadForGPU(PayloadBytes, Parsed, LoadError))
	{
		UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=LoadPayload RHI=%s %s"), *GetName(), ActiveRHI, *LoadError);
		return nullptr;
	}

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

	const uint32 FinalTileSize = FVirtualTextureBuildSettings::ClampAndAlignTileSize(TileSize);
	const uint32 FinalBorderSize = FVirtualTextureBuildSettings::ClampAndAlignTileBorderSize(TileBorderSize);

	UE_LOG(LogNTCVT, Display,
		TEXT("Asset=%s Phase=CreateResource Slot=%d/%d (%s) %dx%d Mips=%d Latent=%dx%dx%d(%d mips) Tile=%u+%u PoolFmt=%s sRGB=%d"),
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
		FinalTileSize,
		FinalBorderSize,
		GPixelFormats[LayerDescs[SlotIndex].PhysicalFormat].Name,
		SRGB ? 1 : 0);

	return new FNTCVirtualTextureResource(
		this,
		TextureSet,
		MoveTemp(Parsed),
		MoveTemp(LayerDescs),
		SlotIndex,
		FinalTileSize,
		FinalBorderSize,
		bWrapBorder,
		bUseBCn);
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
