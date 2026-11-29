// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVirtualTextureLayer.h"

#include "Async/Async.h"
#include "Engine/Texture2D.h"
#include "EngineModule.h"
#include "GlobalShader.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformAtomics.h"
#include "Misc/ScopeLock.h"
#include "NTCPageDecompressShader.h"
#include "NTCSemantic.h"
#include "NTCSubsystem.h"
#include "NTCTextureSet.h"
#include "NTCVTLatentLRUCache.h"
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
#include "RenderingThread.h"
#include "TextureResource.h"
#include "VT/CopyCompressShader.h"
#include "VT/VirtualTextureBuildSettings.h"
#include "VirtualTextureEnum.h"
#include "VirtualTexturing.h"

namespace
{
constexpr int32 kMaxNtcColorMips = 16;
constexpr int32 kBgra4BytesPerPixel = 2;
constexpr int32 kPinnedCoarseMipCount = 2;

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

int64 ComputeLatentMipBytes(int32 BaseLatentW, int32 BaseLatentH, int32 ArraySize, int32 Mip)
{
	const int32 W = FMath::Max(BaseLatentW >> FMath::Min(Mip, 30), 1);
	const int32 H = FMath::Max(BaseLatentH >> FMath::Min(Mip, 30), 1);
	return static_cast<int64>(W) * static_cast<int64>(H) * static_cast<int64>(FMath::Max(ArraySize, 1)) * kBgra4BytesPerPixel;
}

void UploadLatentSlicesOnRenderThread(FRHITexture* LatentTexture, const TArray<FNTCVTLatentSlice>& Slices)
{
	check(IsInRenderingThread());
	if (!LatentTexture)
	{
		return;
	}
	// UE 5.8 中 LockTexture/UnlockTexture 定义在 FRHICommandListImmediate 上，渲染线程可直接获取立即命令列表。
	FRHICommandListImmediate& ImmCmdList = FRHICommandListImmediate::Get();
	for (const FNTCVTLatentSlice& Slice : Slices)
	{
		const FRHILockTextureArgs LockArgs = FRHILockTextureArgs::Lock2DArray(
			LatentTexture,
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
}

struct FNTCVTLayerRuntimeDesc
{
	int32 FirstChannel = 0;
	int32 NumChannels = 3;
	bool bSRGB = false;
	bool bIsNormal = false;
	EPixelFormat PhysicalFormat = PF_BC7;
};

struct FNTCVTSharedProducerEntry;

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

BEGIN_SHADER_PARAMETER_STRUCT(FNTCVTCopyCompressedTileParameters, )
	RDG_TEXTURE_ACCESS(Input, ERHIAccess::CopySrc)
	RDG_TEXTURE_ACCESS(Output, ERHIAccess::CopyDest)
END_SHADER_PARAMETER_STRUCT()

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

	explicit FNTCVirtualTextureFinalizer(const FNTCVTSharedProducerInitDesc& InInit, TAtomic<uint64>& InPagesProducedCounter)
		: ProducerDesc(InInit.ProducerDesc)
		, Constants(InInit.Constants)
		, LatentSRV(InInit.LatentSRV)
		, WeightsSRV(InInit.WeightsSRV)
		, Layers(InInit.Layers)
		, bWrapBorder(InInit.bWrapBorder)
		, bUseBlockCompression(InInit.bUseBlockCompression)
		, PagesProducedCounter(InPagesProducedCounter)
	{
	}

	virtual ~FNTCVirtualTextureFinalizer() = default;

	void AddTile(const FTileEntry& InTile)
	{
		FScopeLock Lock(&TilesMutex);
		TilesToRender.Add(InTile);
	}

	virtual void Finalize(FRDGBuilder& GraphBuilder) override
	{
		TArray<FTileEntry> LocalTiles;
		{
			FScopeLock Lock(&TilesMutex);
			LocalTiles = MoveTemp(TilesToRender);
			TilesToRender.Reset();
		}

		if (LocalTiles.IsEmpty() || !LatentSRV.IsValid() || !WeightsSRV.IsValid())
		{
			return;
		}

		FGlobalShaderMap* GlobalShaderMap = GetGlobalShaderMap(GMaxRHIFeatureLevel);
		TShaderMapRef<FNTCPageDecompressCS> DecompressCS(GlobalShaderMap);
		FRHISamplerState* LatentSampler = TStaticSamplerState<SF_Bilinear, AM_Wrap, AM_Wrap, AM_Clamp>::GetRHI();
		FRHISamplerState* CompressSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();

		const FRDGTextureDesc DummyDesc = FRDGTextureDesc::Create2D(
			FIntPoint(1, 1),
			PF_R8G8B8A8,
			FClearValueBinding::None,
			ETextureCreateFlags::UAV);
		FRDGTextureRef DummyTexture = GraphBuilder.CreateTexture(DummyDesc, TEXT("NTC.VT.DummyLayer"));
		FRDGTextureUAVRef DummyUAV = GraphBuilder.CreateUAV(DummyTexture);

		const int32 NumLayers = FMath::Min(Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);

		for (const FTileEntry& Tile : LocalTiles)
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

			PagesProducedCounter.IncrementExchange();

			if (!bUseBlockCompression)
			{
				continue;
			}

			// Pass 2：对启用 BCn 的激活图层，复用 UE 5.8 内建 FCopyCompressCS 编码写入物理池。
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

	}

private:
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

class FNTCVirtualTextureProducer;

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
	bool bLazyLatentStreaming = true;

	bool operator==(const FNTCVTSharedProducerKey& Other) const
	{
		return TextureSet == Other.TextureSet
			&& PayloadSignatureHash == Other.PayloadSignatureHash
			&& PayloadSize == Other.PayloadSize
			&& TileSize == Other.TileSize
			&& TileBorderSize == Other.TileBorderSize
			&& bWrapBorder == Other.bWrapBorder
			&& bUseBlockCompression == Other.bUseBlockCompression
			&& bLazyLatentStreaming == Other.bLazyLatentStreaming;
	}
	friend uint32 GetTypeHash(const FNTCVTSharedProducerKey& Key)
	{
		uint32 Hash = ::GetTypeHash(Key.TextureSet);
		Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSignatureHash));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.TileSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.TileBorderSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bWrapBorder));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bUseBlockCompression));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bLazyLatentStreaming));
		return Hash;
	}
};

struct FNTCVTSharedProducerEntry
{
	uint64 ProducerId = 0;
	FVirtualTextureProducerHandle ProducerHandle;
	FNTCVirtualTextureProducer* ProducerPtr = nullptr;
	FTextureRHIRef LatentTextureRHI;
	FShaderResourceViewRHIRef LatentSRV;
	FBufferRHIRef WeightsBufferRHI;
	FShaderResourceViewRHIRef WeightsSRV;
	int32 LatentWidth = 0;
	int32 LatentHeight = 0;
	int32 LatentArraySize = 1;
	int32 LatentMipLevels = 1;
	int32 PinnedStartMip = 0;
	/** 按需流送模式下保留压缩态 .ntc 字节，供后台线程池安全只读解压单 Mip（不触碰 UObject）。 */
	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> CompressedPayload;
	int32 RefCount = 0;
};

// 前置声明注册表辅助函数，供 Producer（可能运行于 UE 5.8 RDG 异步 Setup 后台线程）触发异步流送、LRU 记账与全局每帧页预算节流。
void ScheduleAsyncLatentMipLoad(const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry, int32 NeuralMip);
void TouchLatentCacheThreadSafe(uint64 ProducerId, int32 NeuralMip, uint64 CurrentFrame);
bool TryConsumeGlobalPageBudgetThreadSafe(uint32 CurrentFrame, int32 GlobalMaxPagesPerFrame);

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
	FNTCVirtualTextureProducer(const FNTCVTSharedProducerInitDesc& InInit, TAtomic<uint64>& InPagesProducedCounter)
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

	virtual ~FNTCVirtualTextureProducer() override = default;

	void OnNeuralMipUploaded(int32 NeuralMip)
	{
		FScopeLock Lock(&GateMutex);
		RequestGate.MarkNeuralMipResident(NeuralMip);
	}

	void OnNeuralMipEvicted(int32 NeuralMip)
	{
		FScopeLock Lock(&GateMutex);
		RequestGate.EvictNeuralMip(NeuralMip);
	}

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

		const uint32 CurrentFrame = GFrameNumberRenderThread;
		const int32 MaxPagesPerFrame = FNTCVTProducerModule::GetMaxPagesPerFrame();

		const int32 NeuralMipA = GetNeuralMipForColorMip(Constants, vLevel);
		if (NeuralMipA < 0 || NeuralMipA >= LatentMipCount)
		{
			return FVTRequestPageResult(EVTRequestPageStatus::Invalid, 0u);
		}
		// Inference.hlsli:230-233 同时采样 neuralMip 与 neuralMip+1 两级 Latent，需确保两者均已驻留。
		const int32 NeuralMipB = FMath::Min(NeuralMipA + 1, LatentMipCount - 1);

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
			ScheduleAsyncLatentMipLoad(OwnerEntry, NeuralMipA);
		}
		if (bScheduleB)
		{
			ScheduleAsyncLatentMipLoad(OwnerEntry, NeuralMipB);
		}
		if (!bReadyA)
		{
			return FVTRequestPageResult(StatusA, 0u);
		}
		if (!bReadyB)
		{
			return FVTRequestPageResult(StatusB, 0u);
		}

		// 两级 Latent 均已驻留：刷新全局 LRU 时间戳，并受全局 + 单 Producer 每帧页预算共同节流。
		TouchLatentCacheThreadSafe(ProducerId, NeuralMipA, CurrentFrame);
		if (NeuralMipB != NeuralMipA)
		{
			TouchLatentCacheThreadSafe(ProducerId, NeuralMipB, CurrentFrame);
		}

		if (!TryConsumeGlobalPageBudgetThreadSafe(CurrentFrame, MaxPagesPerFrame))
		{
			return FVTRequestPageResult(EVTRequestPageStatus::Saturated, 0u);
		}

		bool bUnusedSchedule = false;
		EVTRequestPageStatus Status = EVTRequestPageStatus::Invalid;
		{
			FScopeLock Lock(&GateMutex);
			Status = RequestGate.EvaluateRequest(vLevel, NeuralMipA, bUnusedSchedule);
		}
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
		const TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe>& CompressedPayload,
		const TArray<FNTCVTLayerRuntimeDesc>& Layers,
		uint32 NumTilesX,
		uint32 NumTilesY,
		uint32 MaxLevel,
		int32 InitialResidentStartMip)
	{
		check(IsInRenderingThread());

		uint64 AllocatedProducerId = 0;
		{
			FScopeLock Lock(&RegistryMutex);
			if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* Existing = Entries.Find(Key))
			{
				(*Existing)->RefCount += 1;
				return (*Existing)->ProducerHandle;
			}
			if (InOutPayload.WeightsBytes.IsEmpty())
			{
				UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=AcquireOrCreate WeightsBytes is empty (resource re-init without payload)."),
					*ProducerName.ToString());
				return FVirtualTextureProducerHandle();
			}
			AllocatedProducerId = ++NextProducerId;
		}

		TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = MakeShared<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>();
		Entry->ProducerId = AllocatedProducerId;
		Entry->RefCount = 1;
		Entry->LatentWidth = InOutPayload.LatentWidth;
		Entry->LatentHeight = InOutPayload.LatentHeight;
		Entry->LatentArraySize = InOutPayload.LatentArraySize;
		Entry->LatentMipLevels = InOutPayload.LatentMipLevels;
		Entry->PinnedStartMip = InitialResidentStartMip;
		Entry->CompressedPayload = Key.bLazyLatentStreaming ? CompressedPayload : nullptr;

		// 1. 创建 PF_B4G4R4A4 Latent Texture2DArray，并上传初始常驻 Mip（按需模式下仅粗层常驻）。
		const FRHITextureCreateDesc LatentDesc = FRHITextureCreateDesc::Create2DArray(
			TEXT("NTC.VT.LatentGrid"),
			InOutPayload.LatentWidth,
			InOutPayload.LatentHeight,
			InOutPayload.LatentArraySize,
			PF_B4G4R4A4)
			.SetNumMips(InOutPayload.LatentMipLevels)
			.SetFlags(ETextureCreateFlags::ShaderResource);

		Entry->LatentTextureRHI = RHICmdList.CreateTexture(LatentDesc);
		UploadLatentSlicesOnRenderThread(Entry->LatentTextureRHI, InOutPayload.LatentSlices);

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
		InitDesc.ProducerId = Entry->ProducerId;
		InitDesc.ProducerDesc = ProducerDesc;
		InitDesc.Constants = InOutPayload.Constants;
		InitDesc.LatentSRV = Entry->LatentSRV;
		InitDesc.WeightsSRV = Entry->WeightsSRV;
		InitDesc.Layers = Layers;
		InitDesc.bWrapBorder = Key.bWrapBorder;
		InitDesc.bUseBlockCompression = Key.bUseBlockCompression;
		InitDesc.LatentMipCount = InOutPayload.LatentMipLevels;
		InitDesc.InitialResidentStartMip = InitialResidentStartMip;
		InitDesc.OwnerEntry = Entry;

		FNTCVirtualTextureProducer* Producer = new FNTCVirtualTextureProducer(InitDesc, PagesProducedTotal);
		Entry->ProducerPtr = Producer;
		Entry->ProducerHandle = GetRendererModule().RegisterVirtualTextureProducer(RHICmdList, ProducerDesc, Producer);

		{
			FScopeLock Lock(&RegistryMutex);
			Entries.Add(Key, Entry);
			EntriesById.Add(Entry->ProducerId, Entry);
		}

		// 将初始常驻 Latent Mip 登记入全局 LRU 缓存预算。
		SyncBudgetAndRegisterMips(Entry, InitialResidentStartMip, InOutPayload.LatentMipLevels - 1, /*bPinned=*/true);
		return Entry->ProducerHandle;
	}

	void OnAsyncLatentMipReady(const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry, int32 NeuralMip, TArray<FNTCVTLatentSlice>&& Slices)
	{
		check(IsInRenderingThread());
		TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin();
		if (!Entry.IsValid() || !Entry->LatentTextureRHI.IsValid() || !Entry->ProducerPtr)
		{
			return;
		}

		UploadLatentSlicesOnRenderThread(Entry->LatentTextureRHI, Slices);
		Entry->ProducerPtr->OnNeuralMipUploaded(NeuralMip);
		LatentMipsLoadedTotal.IncrementExchange();

		const bool bPinned = (NeuralMip >= Entry->PinnedStartMip);
		SyncBudgetAndRegisterMips(Entry, NeuralMip, NeuralMip, bPinned);
	}

	void OnAsyncLatentMipFailed(const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry, int32 NeuralMip, const FString& Error)
	{
		check(IsInRenderingThread());
		if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin())
		{
			if (Entry->ProducerPtr)
			{
				// 解压失败时清除 Pending 状态，允许后续重试而非永久卡在 Pending。
				Entry->ProducerPtr->OnNeuralMipEvicted(NeuralMip);
			}
		}
		UE_LOG(LogNTCVT, Error, TEXT("Phase=AsyncLatentLoad Mip=%d failed: %s"), NeuralMip, *Error);
	}

	bool TryConsumeGlobalPageBudget(uint32 CurrentFrame, int32 GlobalMaxPagesPerFrame)
	{
		FScopeLock Lock(&RegistryMutex);
		if (GlobalBudgetFrameNumber != CurrentFrame)
		{
			GlobalBudgetFrameNumber = CurrentFrame;
			GlobalPagesDispatchedThisFrame = 0;
		}
		if (GlobalPagesDispatchedThisFrame >= FMath::Max(1, GlobalMaxPagesPerFrame))
		{
			return false;
		}
		++GlobalPagesDispatchedThisFrame;
		return true;
	}

	void TouchCache(uint64 ProducerId, int32 NeuralMip, uint64 CurrentFrame)
	{
		FScopeLock Lock(&RegistryMutex);
		LatentCache.Touch(FNTCVTLatentCacheKey{ ProducerId, NeuralMip }, CurrentFrame);
	}

	void Release(const FNTCVTSharedProducerKey& Key)
	{
		check(IsInRenderingThread());
		TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> EntryToDestroy;
		{
			FScopeLock Lock(&RegistryMutex);
			TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* Found = Entries.Find(Key);
			if (!Found)
			{
				return;
			}

			TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = *Found;
			Entry->RefCount -= 1;
			if (Entry->RefCount <= 0)
			{
				LatentCache.RemoveProducer(Entry->ProducerId);
				EntriesById.Remove(Entry->ProducerId);
				Entries.Remove(Key);
				PublishAtomicStatsLocked();
				EntryToDestroy = MoveTemp(Entry);
			}
		}

		if (EntryToDestroy.IsValid())
		{
			DestroyEntryOnRenderThread(EntryToDestroy);
		}
	}

	void ShutdownAll()
	{
		auto CleanupFn = [this]()
		{
			TArray<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> EntriesToDestroy;
			{
				FScopeLock Lock(&RegistryMutex);
				EntriesToDestroy.Reserve(Entries.Num());
				for (TPair<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>>& Pair : Entries)
				{
					EntriesToDestroy.Add(MoveTemp(Pair.Value));
				}
				Entries.Reset();
				EntriesById.Reset();
				LatentCache.Reset();
				PublishAtomicStatsLocked();
			}
			for (const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry : EntriesToDestroy)
			{
				DestroyEntryOnRenderThread(Entry);
			}
		};
		if (IsInRenderingThread() || !GIsThreadedRendering)
		{
			CleanupFn();
		}
		else
		{
			ENQUEUE_RENDER_COMMAND(NTCVTShutdownSharedProducers)([CleanupFn](FRHICommandListImmediate&)
			{
				CleanupFn();
			});
			FlushRenderingCommands();
		}
	}

#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> FindEntryByHandleForTest(const FVirtualTextureProducerHandle& Handle) const
	{
		FScopeLock Lock(&RegistryMutex);
		for (const TPair<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>>& Pair : Entries)
		{
			if (Pair.Value.IsValid() && Pair.Value->ProducerHandle == Handle)
			{
				return Pair.Value;
			}
		}
		return nullptr;
	}
#endif

	void GetStats(FNTCVTRuntimeStats& OutStats) const
	{
		// 全部从原子快照读取，Game Thread 调用无锁且无数据竞态。
		OutStats.ActiveProducers = AtomicActiveProducers.Load();
		OutStats.LatentCacheResidentBytes = AtomicLatentResidentBytes.Load();
		OutStats.LatentCacheBudgetBytes = static_cast<int64>(FNTCVTProducerModule::GetLatentCacheBudgetMB()) * 1024ll * 1024ll;
		OutStats.LatentCacheEntries = AtomicLatentEntryCount.Load();
		OutStats.PagesProducedTotal = PagesProducedTotal.Load();
		OutStats.LatentMipsLoadedTotal = LatentMipsLoadedTotal.Load();
		OutStats.LatentMipsEvictedTotal = LatentMipsEvictedTotal.Load();
	}

private:
	void DestroyEntryOnRenderThread(const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry)
	{
		check(IsInRenderingThread());
		if (!Entry.IsValid())
		{
			return;
		}
		Entry->ProducerPtr = nullptr;
		if (Entry->ProducerHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("Renderer")))
		{
			GetRendererModule().ReleaseVirtualTextureProducer(Entry->ProducerHandle);
			Entry->ProducerHandle = FVirtualTextureProducerHandle();
		}
		Entry->LatentSRV.SafeRelease();
		Entry->LatentTextureRHI.SafeRelease();
		Entry->WeightsSRV.SafeRelease();
		Entry->WeightsBufferRHI.SafeRelease();
		Entry->CompressedPayload.Reset();
	}

	void ApplyEvictionsOnRenderThread(const TArray<FNTCVTLatentCacheKey>& Evicted)
	{
		check(IsInRenderingThread());
		if (Evicted.IsEmpty())
		{
			return;
		}
		TArray<TPair<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>, int32>> Victims;
		Victims.Reserve(Evicted.Num());
		{
			FScopeLock Lock(&RegistryMutex);
			for (const FNTCVTLatentCacheKey& Key : Evicted)
			{
				if (TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* WeakPtr = EntriesById.Find(Key.ProducerId))
				{
					if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Victim = WeakPtr->Pin())
					{
						Victims.Emplace(MoveTemp(Victim), Key.NeuralMip);
					}
				}
			}
		}

		for (const TPair<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>, int32>& Pair : Victims)
		{
			if (Pair.Key->ProducerPtr)
			{
				Pair.Key->ProducerPtr->OnNeuralMipEvicted(Pair.Value);
			}
		}
		LatentMipsEvictedTotal.AddExchange(static_cast<uint64>(Evicted.Num()));
	}

	void SyncBudgetAndRegisterMips(const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry, int32 StartMip, int32 EndMip, bool bPinned)
	{
		check(IsInRenderingThread());
		const int64 BudgetBytes = static_cast<int64>(FNTCVTProducerModule::GetLatentCacheBudgetMB()) * 1024ll * 1024ll;
		TArray<FNTCVTLatentCacheKey> Evicted;
		{
			FScopeLock Lock(&RegistryMutex);
			if (LatentCache.GetBudgetBytes() != BudgetBytes)
			{
				LatentCache.SetBudgetBytes(BudgetBytes, Evicted);
			}
			for (int32 Mip = StartMip; Mip <= EndMip; ++Mip)
			{
				const int64 MipBytes = ComputeLatentMipBytes(Entry->LatentWidth, Entry->LatentHeight, Entry->LatentArraySize, Mip);
				LatentCache.InsertOrUpdate(
					FNTCVTLatentCacheKey{ Entry->ProducerId, Mip },
					MipBytes,
					GFrameNumberRenderThread,
					bPinned,
					Evicted);
			}
			PublishAtomicStatsLocked();
		}
		ApplyEvictionsOnRenderThread(Evicted);
	}

	void PublishAtomicStatsLocked()
	{
		AtomicActiveProducers.Store(Entries.Num());
		AtomicLatentResidentBytes.Store(LatentCache.GetResidentBytes());
		AtomicLatentEntryCount.Store(LatentCache.GetEntryCount());
	}

	mutable FCriticalSection RegistryMutex;
	uint64 NextProducerId = 0;
	uint32 GlobalBudgetFrameNumber = MAX_uint32;
	int32 GlobalPagesDispatchedThisFrame = 0;
	FNTCVTLatentLRUCache LatentCache;
	TMap<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> Entries;
	TMap<uint64, TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> EntriesById;
	TAtomic<int32> AtomicActiveProducers{ 0 };
	TAtomic<int64> AtomicLatentResidentBytes{ 0 };
	TAtomic<int32> AtomicLatentEntryCount{ 0 };
	TAtomic<uint64> PagesProducedTotal{ 0 };
	TAtomic<uint64> LatentMipsLoadedTotal{ 0 };
	TAtomic<uint64> LatentMipsEvictedTotal{ 0 };
};

void ScheduleAsyncLatentMipLoad(const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry, int32 NeuralMip)
{
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin();
	if (!Entry.IsValid() || !Entry->CompressedPayload.IsValid())
	{
		const FString ErrorMsg = TEXT("Missing compressed payload for async latent load");
		if (IsInRenderingThread())
		{
			FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, ErrorMsg);
		}
		else
		{
			ENQUEUE_RENDER_COMMAND(NTCVTAsyncLatentMipMissingPayload)(
				[WeakEntry, NeuralMip, ErrorMsg](FRHICommandListImmediate&)
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, ErrorMsg);
				});
		}
		return;
	}

	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> PayloadCopy = Entry->CompressedPayload;
	// 严格遵守 A-M6：仅在后台线程池执行 CPU GDeflate 解压，完成后切回渲染线程执行 RHI 上传。
	Async(EAsyncExecution::ThreadPool, [WeakEntry, PayloadCopy, NeuralMip]()
	{
		TArray<FNTCVTLatentSlice> Slices;
		FString Error;
		const bool bOk = NTCVTDecompressLatentMip(*PayloadCopy, NeuralMip, Slices, Error);

		ENQUEUE_RENDER_COMMAND(NTCVTUploadAsyncLatentMip)(
			[WeakEntry, NeuralMip, bOk, Slices = MoveTemp(Slices), Error = MoveTemp(Error)](FRHICommandListImmediate&) mutable
			{
				if (bOk)
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipReady(WeakEntry, NeuralMip, MoveTemp(Slices));
				}
				else
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, Error);
				}
			});
	});
}

void TouchLatentCacheThreadSafe(uint64 ProducerId, int32 NeuralMip, uint64 CurrentFrame)
{
	FNTCVTSharedProducerRegistry::Get().TouchCache(ProducerId, NeuralMip, CurrentFrame);
}

bool TryConsumeGlobalPageBudgetThreadSafe(uint32 CurrentFrame, int32 GlobalMaxPagesPerFrame)
{
	return FNTCVTSharedProducerRegistry::Get().TryConsumeGlobalPageBudget(CurrentFrame, GlobalMaxPagesPerFrame);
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

void NTCVTShutdownSharedProducers()
{
	FNTCVTSharedProducerRegistry::Get().ShutdownAll();
}

void NTCVTGetSharedProducerStats(FNTCVTRuntimeStats& OutStats)
{
	FNTCVTSharedProducerRegistry::Get().GetStats(OutStats);
}

#if WITH_DEV_AUTOMATION_TESTS
EVTRequestPageStatus NTCVTTest_RequestPageOnWorkerThread(const FVirtualTextureProducerHandle& Handle, uint8 LayerMask, uint8 VLevel, uint64 VAddress)
{
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry =
		FNTCVTSharedProducerRegistry::Get().FindEntryByHandleForTest(Handle);
	if (!Entry.IsValid() || !Entry->ProducerPtr)
	{
		return EVTRequestPageStatus::Invalid;
	}
	FNTCVirtualTextureProducer* Producer = Entry->ProducerPtr;
	FRHICommandListBase* CmdListPtr = nullptr;
	ENQUEUE_RENDER_COMMAND(NTCVTTestGrabCmdList)([&CmdListPtr](FRHICommandListImmediate& RHICmdList)
	{
		CmdListPtr = &RHICmdList;
	});
	FlushRenderingCommands();

	TFuture<EVTRequestPageStatus> Future = Async(EAsyncExecution::ThreadPool, [Producer, CmdListPtr, Handle, LayerMask, VLevel, VAddress]()
	{
		// 模拟 UE 5.8 FVirtualTextureSystem::BeginUpdate 在后台工作线程调用 RequestPageData（IsInRenderingThread()==false）。
		check(!IsInRenderingThread());
		return Producer->RequestPageData(*CmdListPtr, Handle, LayerMask, VLevel, VAddress, EVTRequestPagePriority::Normal).Status;
	});
	return Future.Get();
}
#endif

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

	const uint32 FinalTileSize = FVirtualTextureBuildSettings::ClampAndAlignTileSize(TileSize);
	const uint32 FinalBorderSize = FVirtualTextureBuildSettings::ClampAndAlignTileBorderSize(TileBorderSize);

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
