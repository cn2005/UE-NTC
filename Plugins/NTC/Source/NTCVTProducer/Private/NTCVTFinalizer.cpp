// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTFinalizer.h"

#include "GlobalShader.h"
#include "Misc/ScopeLock.h"
#include "NTCPageDecompressShader.h"
#include "NTCVTPageMath.h"
#include "NTCVTSharedProducerRegistry.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "RHIStaticStates.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "VT/CopyCompressShader.h"

DECLARE_GPU_STAT_NAMED(NTCVTPageProduce, TEXT("NTC.VT.PageProduce"));
DECLARE_GPU_STAT_NAMED(NTCVTPageDecompress, TEXT("NTC.VT.PageDecompress"));
DECLARE_GPU_STAT_NAMED(NTCVTCompressBCn, TEXT("NTC.VT.CompressBCn"));

namespace
{
BEGIN_SHADER_PARAMETER_STRUCT(FNTCVTCopyCompressedTileParameters, )
	RDG_TEXTURE_ACCESS(Input, ERHIAccess::CopySrc)
	RDG_TEXTURE_ACCESS(Output, ERHIAccess::CopyDest)
END_SHADER_PARAMETER_STRUCT()
} // namespace

FNTCVirtualTextureFinalizer::FNTCVirtualTextureFinalizer(
	const FNTCVTSharedProducerInitDesc& InInit,
	TAtomic<uint64>& InPagesProducedCounter)
	: ProducerId(InInit.ProducerId)
	, ProducerDesc(InInit.ProducerDesc)
	, Constants(InInit.Constants)
	, LatentSRV(InInit.LatentSRV)
	, WeightsSRV(InInit.WeightsSRV)
	, Layers(InInit.Layers)
	, bWrapBorder(InInit.bWrapBorder)
	, bUseBlockCompression(InInit.bUseBlockCompression)
	, PagesProducedCounter(InPagesProducedCounter)
{
}

void FNTCVirtualTextureFinalizer::AddTile(const FTileEntry& InTile)
{
	FScopeLock Lock(&TilesMutex);
	TilesToRender.Add(InTile);
}

void FNTCVirtualTextureFinalizer::Finalize(FRDGBuilder& GraphBuilder)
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

	TRACE_CPUPROFILER_EVENT_SCOPE(FNTCVirtualTextureFinalizer_Finalize);
	RDG_EVENT_SCOPE_STAT(GraphBuilder, NTCVTPageProduce, "NTC.VT.PageProduce");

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

	// 合并同帧内同一虚拟页 (VLevel, VAddress) 来自不同 PhysicalGroup 的缺页请求，确保每页仅执行 1 次 MLP 推理。
	TArray<FTileEntry> MergedTiles;
	MergedTiles.Reserve(LocalTiles.Num());
	TMap<TPair<uint8, uint64>, int32> TileIndexMap;
	for (const FTileEntry& RawTile : LocalTiles)
	{
		const TPair<uint8, uint64> Key(RawTile.VLevel, RawTile.VAddress);
		if (const int32* ExistingIdx = TileIndexMap.Find(Key))
		{
			FTileEntry& Merged = MergedTiles[*ExistingIdx];
			Merged.LayerMask |= RawTile.LayerMask;
			for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
			{
				if ((RawTile.LayerMask & (1u << LayerIdx)) != 0u && RawTile.Targets[LayerIdx].PooledRenderTarget != nullptr)
				{
					Merged.Targets[LayerIdx] = RawTile.Targets[LayerIdx];
				}
			}
		}
		else
		{
			TileIndexMap.Add(Key, MergedTiles.Num());
			MergedTiles.Add(RawTile);
		}
	}

	for (const FTileEntry& Tile : MergedTiles)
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
		{
			RDG_EVENT_SCOPE_STAT(GraphBuilder, NTCVTPageDecompress, "NTC.VT.PageDecompress");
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

			for (int32 Mip = 0; Mip < kNTCVTMaxColorMips; ++Mip)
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
		}

		PagesProducedCounter.IncrementExchange();
		FNTCVTSharedProducerRegistry::Get().RecordPageReady(ProducerId, Tile.VLevel, Tile.VAddress);

		if (!bUseBlockCompression)
		{
			continue;
		}

		// Pass 2：对启用 BCn 的激活图层，复用 UE 5.8 内建 FCopyCompressCS 编码写入物理池。
		RDG_EVENT_SCOPE_STAT(GraphBuilder, NTCVTCompressBCn, "NTC.VT.CompressBCn");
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
