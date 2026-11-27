// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"

/**
 * 方案 A Pass 1：页级 NTC MLP 推理 Compute Shader（SM 6.4+ DP4a INT8）。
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
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, OutputTexture)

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
		SHADER_PARAMETER(FIntPoint, DestOrigin)
		SHADER_PARAMETER(int32, TileSize)
		SHADER_PARAMETER(int32, MipLevel)
		SHADER_PARAMETER(int32, FirstChannel)
		SHADER_PARAMETER(int32, NumChannels)
		SHADER_PARAMETER(int32, WrapBorder)
		SHADER_PARAMETER(int32, ConvertToLinear)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};
