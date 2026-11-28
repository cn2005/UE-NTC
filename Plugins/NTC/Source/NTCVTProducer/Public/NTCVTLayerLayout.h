// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "PixelFormat.h"

/**
 * 方案 A M1：多层物理池格式与 UAV 别名格式决策（纯 C++ 契约，可独立单测）。
 * 对应规格 docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md §3.1 & §3.3。
 */
struct NTCVTPRODUCER_API FNTCVTLayerLayout
{
	/** UE VT 单 Producer 物理组最大支持图层数（与 VIRTUALTEXTURE_SPACE_MAXLAYERS 对齐）。 */
	static constexpr int32 MaxLayersPerProducer = 8;

	/**
	 * 根据槽位通道数、是否法线语义以及是否启用 BCn 块压缩，确定 VT 物理池像素格式。
	 * - 禁用压缩（M0 基准对照）-> PF_B8G8R8A8
	 * - 1 通道 -> PF_BC4
	 * - 法线（或 2 通道）-> PF_BC5
	 * - 3/4 通道 -> PF_BC7
	 */
	static EPixelFormat ResolvePhysicalPoolFormat(int32 NumChannels, bool bIsNormalSemantic, bool bUseBlockCompression);

	/**
	 * 返回用于 GRHISupportsUAVFormatAliasing 直写压缩块的整型 UAV 别名格式：
	 * - 64-bit 块（PF_BC4 / PF_DXT1）-> PF_R32G32_UINT
	 * - 128-bit 块（PF_BC5 / PF_BC7 / PF_DXT5 / PF_BC6H）-> PF_R32G32B32A32_UINT
	 * - 非块压缩格式 -> PF_Unknown
	 */
	static EPixelFormat ResolveBlockAliasUAVFormat(EPixelFormat CompressedFormat);

	/** 判断给定压缩格式是否使用 64-bit 块别名（PF_R32G32_UINT）。 */
	static bool Is64BitBlockFormat(EPixelFormat CompressedFormat);

	/** 将请求 LayerMask 裁剪到 [0, NumLayers) 有效图层范围。 */
	static uint8 ClampLayerMask(int32 NumLayers, uint8 RequestedMask);
};
