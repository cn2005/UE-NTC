// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "GlobalShader.h"
#include "NTCVTLayerLayout.h"
#include "ShaderParameterStruct.h"

/**
 * 方案 A Pass 1（M1 多层共享）：页级 NTC MLP 推理 Compute Shader（SM 6.4+ DP4a INT8）。
 * 单次 Dispatch 仅执行 1 次 MLP 推理，同时写出最多 8 个 PBR 图层。
 */
class FNTCPageDecompressCS : public FGlobalShader
{
public:
	static constexpr uint32 ThreadGroupSize = 8;

	DECLARE_GLOBAL_SHADER(FNTCPageDecompressCS);
	SHADER_USE_PARAMETER_STRUCT(FNTCPageDecompressCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_SRV(Texture2DArray, LatentTexture)
		SHADER_PARAMETER_SAMPLER(SamplerState, LatentSampler)
		SHADER_PARAMETER_SRV(ByteAddressBuffer, WeightsBuffer)

		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer0)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer1)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer2)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer3)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer4)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer5)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer6)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputLayer7)

		SHADER_PARAMETER_ARRAY(FIntVector4, ColorMips, [16])
		SHADER_PARAMETER(FIntVector4, NetworkWeightOffsets)
		SHADER_PARAMETER(FIntVector4, NetworkBiasOffsets)
		SHADER_PARAMETER(FIntVector4, NetworkScaleOffsets)
		SHADER_PARAMETER(int32, ImageWidth)
		SHADER_PARAMETER(int32, ImageHeight)
		SHADER_PARAMETER(int32, ImageMips)
		SHADER_PARAMETER(uint32, ValidChannelMask)
		SHADER_PARAMETER(uint32, ChannelColorSpaces)

		SHADER_PARAMETER(FIntPoint, PageOrigin)
		SHADER_PARAMETER(FIntPoint, PageSize)
		SHADER_PARAMETER(int32, TileSize)
		SHADER_PARAMETER(int32, MipLevel)
		SHADER_PARAMETER(int32, WrapBorder)

		SHADER_PARAMETER_ARRAY(FIntVector4, LayerChannelDesc, [FNTCVTLayerLayout::MaxLayersPerProducer])
		SHADER_PARAMETER_ARRAY(FIntVector4, LayerDestOrigin, [FNTCVTLayerLayout::MaxLayersPerProducer])
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};
