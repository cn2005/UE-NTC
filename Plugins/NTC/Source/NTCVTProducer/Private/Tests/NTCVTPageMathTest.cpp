// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "Misc/AutomationTest.h"
#include "NTCVTPageMath.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
void CheckIntPoint(FAutomationTestBase& Test, const TCHAR* Label, const FIntPoint& Actual, const FIntPoint& Expected)
{
	Test.TestEqual(FString::Printf(TEXT("%s.X"), Label), Actual.X, Expected.X);
	Test.TestEqual(FString::Printf(TEXT("%s.Y"), Label), Actual.Y, Expected.Y);
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageMathMortonTest,
	"NTC.VT.PageMath.DecodeMortonTileCoord",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageMathMortonTest::RunTest(const FString& Parameters)
{
	// 独立手算真值：X 占偶数位，Y 占奇数位。
	// X=3 (0b11) -> 0b0101 (5), Y=2 (0b10) -> 0b1000 (8), vAddress = 5 | 8 = 13。
	CheckIntPoint(*this, TEXT("vAddress=0"), FNTCVTPageMath::DecodeMortonTileCoord(0ull), FIntPoint(0, 0));
	CheckIntPoint(*this, TEXT("vAddress=1"), FNTCVTPageMath::DecodeMortonTileCoord(1ull), FIntPoint(1, 0));
	CheckIntPoint(*this, TEXT("vAddress=2"), FNTCVTPageMath::DecodeMortonTileCoord(2ull), FIntPoint(0, 1));
	CheckIntPoint(*this, TEXT("vAddress=3"), FNTCVTPageMath::DecodeMortonTileCoord(3ull), FIntPoint(1, 1));
	CheckIntPoint(*this, TEXT("vAddress=13"), FNTCVTPageMath::DecodeMortonTileCoord(13ull), FIntPoint(3, 2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageMathMipDimTest,
	"NTC.VT.PageMath.ComputeMipDimensions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageMathMipDimTest::RunTest(const FString& Parameters)
{
	// 非方形纹理 2048x1024，验证常规 Mip 与尾部 1x1 钳位（含大 vLevel 防右移 UB）。
	CheckIntPoint(*this, TEXT("Mip 0"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 0), FIntPoint(2048, 1024));
	CheckIntPoint(*this, TEXT("Mip 1"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 1), FIntPoint(1024, 512));
	CheckIntPoint(*this, TEXT("Mip 10"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 10), FIntPoint(2, 1));
	CheckIntPoint(*this, TEXT("Mip 11"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 11), FIntPoint(1, 1));
	CheckIntPoint(*this, TEXT("Mip 15 clamped"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 15), FIntPoint(1, 1));
	CheckIntPoint(*this, TEXT("Mip 32 safe"), FNTCVTPageMath::ComputeMipDimensions(2048, 1024, 32), FIntPoint(1, 1));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageMathSourceRectTest,
	"NTC.VT.PageMath.ComputePageSourceRect",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageMathSourceRectTest::RunTest(const FString& Parameters)
{
	// 规格 §3.2：TileSize=128, BorderSize=4 -> 136x136。
	FNTCVTPageCoordInput OriginInput;
	OriginInput.VAddress = 0ull; // (0, 0)
	OriginInput.VLevel = 0;
	OriginInput.TileSize = 128;
	OriginInput.BorderSize = 4;
	const FNTCVTPageRect OriginRect = FNTCVTPageMath::ComputePageSourceRect(OriginInput);
	TestEqual(TEXT("Origin Left"), OriginRect.Left, -4);
	TestEqual(TEXT("Origin Top"), OriginRect.Top, -4);
	TestEqual(TEXT("Origin Width"), OriginRect.Width, 136);
	TestEqual(TEXT("Origin Height"), OriginRect.Height, 136);

	FNTCVTPageCoordInput InteriorInput = OriginInput;
	InteriorInput.VAddress = 13ull; // (3, 2)
	const FNTCVTPageRect InteriorRect = FNTCVTPageMath::ComputePageSourceRect(InteriorInput);
	// Left = 3*128 - 4 = 380, Top = 2*128 - 4 = 252
	TestEqual(TEXT("Interior (3,2) Left"), InteriorRect.Left, 380);
	TestEqual(TEXT("Interior (3,2) Top"), InteriorRect.Top, 252);
	TestEqual(TEXT("Interior (3,2) Width"), InteriorRect.Width, 136);
	TestEqual(TEXT("Interior (3,2) Height"), InteriorRect.Height, 136);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageMathBorderTexelTest,
	"NTC.VT.PageMath.ResolveBorderTexel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageMathBorderTexelTest::RunTest(const FString& Parameters)
{
	// Wrap 模式：负数与超上界均周期回绕。
	TestEqual(TEXT("Wrap 0"), FNTCVTPageMath::ResolveBorderTexel(0, 128, true), 0);
	TestEqual(TEXT("Wrap 127"), FNTCVTPageMath::ResolveBorderTexel(127, 128, true), 127);
	TestEqual(TEXT("Wrap -1"), FNTCVTPageMath::ResolveBorderTexel(-1, 128, true), 127);
	TestEqual(TEXT("Wrap -4"), FNTCVTPageMath::ResolveBorderTexel(-4, 128, true), 124);
	TestEqual(TEXT("Wrap 128"), FNTCVTPageMath::ResolveBorderTexel(128, 128, true), 0);
	TestEqual(TEXT("Wrap 131"), FNTCVTPageMath::ResolveBorderTexel(131, 128, true), 3);
	TestEqual(TEXT("Wrap -129"), FNTCVTPageMath::ResolveBorderTexel(-129, 128, true), 127);

	// Clamp 模式：钳位在 [0, MipExtent-1]。
	TestEqual(TEXT("Clamp -4"), FNTCVTPageMath::ResolveBorderTexel(-4, 128, false), 0);
	TestEqual(TEXT("Clamp 131"), FNTCVTPageMath::ResolveBorderTexel(131, 128, false), 127);

	// 尾部 1x1 Mip：任意坐标恒为 0。
	TestEqual(TEXT("MipExtent=1 Wrap"), FNTCVTPageMath::ResolveBorderTexel(-4, 1, true), 0);
	TestEqual(TEXT("MipExtent=1 Clamp"), FNTCVTPageMath::ResolveBorderTexel(5, 1, false), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageMathPhysicalDestTest,
	"NTC.VT.PageMath.ComputePhysicalDestOrigin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageMathPhysicalDestTest::RunTest(const FString& Parameters)
{
	// PhysicalTileSize = 128 + 2*4 = 136 -> (2*136, 5*136) = (272, 680)
	CheckIntPoint(
		*this,
		TEXT("PageLocation (2,5)"),
		FNTCVTPageMath::ComputePhysicalDestOrigin(FIntPoint(2, 5), 128, 4),
		FIntPoint(272, 680));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
