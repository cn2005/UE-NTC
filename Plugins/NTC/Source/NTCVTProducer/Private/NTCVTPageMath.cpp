// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTPageMath.h"

FIntPoint FNTCVTPageMath::DecodeMortonTileCoord(uint64 VAddress)
{
	// UE VT 将二维页索引按位交错打包：偶数位为 TileX，奇数位为 TileY（见 VirtualTextureAdapter.cpp:346-347）。
	const int32 TileX = static_cast<int32>(FMath::ReverseMortonCode2_64(VAddress));
	const int32 TileY = static_cast<int32>(FMath::ReverseMortonCode2_64(VAddress >> 1));
	return FIntPoint(TileX, TileY);
}

FIntPoint FNTCVTPageMath::ComputeMipDimensions(int32 BaseWidth, int32 BaseHeight, uint8 VLevel)
{
	if (BaseWidth <= 0 || BaseHeight <= 0)
	{
		return FIntPoint(1, 1);
	}
	// 防止 VLevel >= 31 导致有符号 32 位右移 UB。
	if (VLevel >= 31)
	{
		return FIntPoint(1, 1);
	}
	const int32 MipW = FMath::Max(BaseWidth >> VLevel, 1);
	const int32 MipH = FMath::Max(BaseHeight >> VLevel, 1);
	return FIntPoint(MipW, MipH);
}

FNTCVTPageRect FNTCVTPageMath::ComputePageSourceRect(const FNTCVTPageCoordInput& Input)
{
	const FIntPoint TileCoord = DecodeMortonTileCoord(Input.VAddress);
	const int32 PhysicalTileSize = Input.TileSize + 2 * Input.BorderSize;

	FNTCVTPageRect Rect;
	Rect.Left = TileCoord.X * Input.TileSize - Input.BorderSize;
	Rect.Top = TileCoord.Y * Input.TileSize - Input.BorderSize;
	Rect.Width = PhysicalTileSize;
	Rect.Height = PhysicalTileSize;
	return Rect;
}

int32 FNTCVTPageMath::ResolveBorderTexel(int32 Coord, int32 MipExtent, bool bWrap)
{
	if (MipExtent <= 1)
	{
		return 0;
	}
	if (bWrap)
	{
		// 欧几里得正模，确保负坐标（如 -1 -> MipExtent - 1）正确周期回绕。
		const int32 Mod = Coord % MipExtent;
		return Mod < 0 ? (Mod + MipExtent) : Mod;
	}
	return FMath::Clamp(Coord, 0, MipExtent - 1);
}

FIntPoint FNTCVTPageMath::ComputePhysicalDestOrigin(const FIntPoint& PageLocation, int32 TileSize, int32 BorderSize)
{
	const int32 PhysicalTileSize = TileSize + 2 * BorderSize;
	return FIntPoint(PageLocation.X * PhysicalTileSize, PageLocation.Y * PhysicalTileSize);
}
