// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCPageDecompressShader.h"

#include "DataDrivenShaderPlatformInfo.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "ShaderCompilerCore.h"

namespace
{
FString GetLibNtcShadersDir()
{
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("NTC")))
	{
		return FPaths::Combine(Plugin->GetBaseDir(), TEXT("ThirdParty/LibNTC/include/libntc/shaders"));
	}
	return FString();
}
} // namespace

bool FNTCPageDecompressCS::ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
{
	// 仅在 PC D3D12 SM6（支持 DP4a dot4add_i8packed）且本地已放置 LibNTC 头文件时编译。
	if (Parameters.Platform != SP_PCD3D_SM6)
	{
		return false;
	}
	const FString ShadersDir = GetLibNtcShadersDir();
	return !ShadersDir.IsEmpty() && FPaths::FileExists(FPaths::Combine(ShadersDir, TEXT("Inference.hlsli")));
}

void FNTCPageDecompressCS::ModifyCompilationEnvironment(
	const FGlobalShaderPermutationParameters& Parameters,
	FShaderCompilerEnvironment& OutEnvironment)
{
	FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
	// Inference.hlsli 使用 HLSL 2021 模板语法与 dot4add_i8packed（SM 6.4+）。
	OutEnvironment.CompilerFlags.Add(CFLAG_ForceDXC);

	// UE ShaderCore 仅允许虚拟路径使用 .ush/.usf 扩展名，不允许 .hlsli/.h。
	// 通过内存虚拟映射动态注入 LibNTC 官方头文件，既 100% 复用原版数学逻辑，又避免把 NVIDIA 专有文件复制到仓库源码树。
	const FString ShadersDir = GetLibNtcShadersDir();
	if (ShadersDir.IsEmpty())
	{
		return;
	}

	FString ConstantsSrc;
	FString ColorSpacesSrc;
	FString InferenceSrc;
	if (FFileHelper::LoadFileToString(ConstantsSrc, *FPaths::Combine(ShadersDir, TEXT("InferenceConstants.h")))
		&& FFileHelper::LoadFileToString(ColorSpacesSrc, *FPaths::Combine(ShadersDir, TEXT("ColorSpaces.hlsli")))
		&& FFileHelper::LoadFileToString(InferenceSrc, *FPaths::Combine(ShadersDir, TEXT("Inference.hlsli"))))
	{
		InferenceSrc.ReplaceInline(TEXT("#include \"InferenceConstants.h\""), TEXT("#include \"/Plugin/NTCVT/LibNTC/InferenceConstants.ush\""));
		InferenceSrc.ReplaceInline(TEXT("#include \"ColorSpaces.hlsli\""), TEXT("#include \"/Plugin/NTCVT/LibNTC/ColorSpaces.ush\""));

		OutEnvironment.IncludeVirtualPathToContentsMap.Add(TEXT("/Plugin/NTCVT/LibNTC/InferenceConstants.ush"), MoveTemp(ConstantsSrc));
		OutEnvironment.IncludeVirtualPathToContentsMap.Add(TEXT("/Plugin/NTCVT/LibNTC/ColorSpaces.ush"), MoveTemp(ColorSpacesSrc));
		OutEnvironment.IncludeVirtualPathToContentsMap.Add(TEXT("/Plugin/NTCVT/LibNTC/Inference.ush"), MoveTemp(InferenceSrc));
	}
}

IMPLEMENT_GLOBAL_SHADER(FNTCPageDecompressCS, "/Plugin/NTCVT/Private/NTCPageDecompress.usf", "MainCS", SF_Compute);
