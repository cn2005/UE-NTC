// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"

/**
 * 方案 A Seam 1：虚拟纹理缺页请求的坐标输入。
 */
struct NTCVTPRODUCER_API FNTCVTPageCoordInput
{
	/** UE VT 传入的莫顿码页地址（bit-interleaved TileX/TileY）。 */
	uint64 VAddress = 0;

	/** 请求的 Mip 层级（0 为最高分辨率）。 */
	uint8 VLevel = 0;

	/** 单页有效像素宽高（不含 Border，典型 128）。 */
	int32 TileSize = 128;

	/** 四周单侧边界像素数（典型 4，总物理页宽 = TileSize + 2 * BorderSize）。 */
	int32 BorderSize = 4;
};

/**
 * 虚拟页在对应 Mip 像素坐标系下需要采样的源矩形（含四周 Border，Left/Top 可为负）。
 */
struct NTCVTPRODUCER_API FNTCVTPageRect
{
	int32 Left = 0;
	int32 Top = 0;
	int32 Width = 0;
	int32 Height = 0;

	bool operator==(const FNTCVTPageRect& Other) const
	{
		return Left == Other.Left
			&& Top == Other.Top
			&& Width == Other.Width
			&& Height == Other.Height;
	}
};

/**
 * 方案 A Seam 1（纯 C++ 数学契约）：
 * 负责 UE VT 虚拟页地址、Mip 尺寸、Border 越界像素和物理池目标起点的确定性计算。
 * 对应规格 docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md §3.2。
 */
struct NTCVTPRODUCER_API FNTCVTPageMath
{
	/** 从 64-bit Morton 码 vAddress 解出二维页索引 (TileX, TileY)。 */
	static FIntPoint DecodeMortonTileCoord(uint64 VAddress);

	/** 计算 vLevel 处的纹理像素宽高，最小钳位至 1×1（防止小 Mip 右移归零）。 */
	static FIntPoint ComputeMipDimensions(int32 BaseWidth, int32 BaseHeight, uint8 VLevel);

	/** 计算包含四周 TileBorderSize 的源像素矩形（Left/Top 允许为负以表达越界 Border）。 */
	static FNTCVTPageRect ComputePageSourceRect(const FNTCVTPageCoordInput& Input);

	/**
	 * 将可能越界（< 0 或 >= MipExtent）的 Border 像素坐标映射回 [0, MipExtent - 1]。
	 * @param bWrap true 按周期取模（无缝贴图），false 钳位到边界。
	 */
	static int32 ResolveBorderTexel(int32 Coord, int32 MipExtent, bool bWrap);

	/** 计算该页在 VT 物理池纹理中的写入起点（像素坐标）。 */
	static FIntPoint ComputePhysicalDestOrigin(const FIntPoint& PageLocation, int32 TileSize, int32 BorderSize);
};
