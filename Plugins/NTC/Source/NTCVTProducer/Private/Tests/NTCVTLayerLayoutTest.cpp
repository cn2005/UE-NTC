// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "Misc/AutomationTest.h"
#include "NTCVTLayerLayout.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTLayerLayoutFormatTest,
	"NTC.VT.LayerLayout.ResolveFormatsAndMask",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTLayerLayoutFormatTest::RunTest(const FString& Parameters)
{
	// 1. 关闭块压缩（M0 无压缩基准）-> 统一 PF_B8G8R8A8。
	TestEqual(TEXT("Uncompressed Albedo -> BGRA8"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(3, false, false)), static_cast<uint8>(PF_B8G8R8A8));
	TestEqual(TEXT("Uncompressed Normal -> BGRA8"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(2, true, false)), static_cast<uint8>(PF_B8G8R8A8));
	TestEqual(TEXT("Uncompressed Gray -> BGRA8"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(1, false, false)), static_cast<uint8>(PF_B8G8R8A8));

	// 2. 开启块压缩（M1 BCn 物理池）-> BC7 / BC5 / BC4。
	TestEqual(TEXT("BCn Albedo 3ch -> BC7"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(3, false, true)), static_cast<uint8>(PF_BC7));
	TestEqual(TEXT("BCn RGBA 4ch -> BC7"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(4, false, true)), static_cast<uint8>(PF_BC7));
	TestEqual(TEXT("BCn Normal 2ch -> BC5"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(2, true, true)), static_cast<uint8>(PF_BC5));
	TestEqual(TEXT("BCn Normal 3ch -> BC5"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(3, true, true)), static_cast<uint8>(PF_BC5));
	TestEqual(TEXT("BCn Roughness 1ch -> BC4"), static_cast<uint8>(FNTCVTLayerLayout::ResolvePhysicalPoolFormat(1, false, true)), static_cast<uint8>(PF_BC4));

	// 3. UAV 格式别名映射（规格 §0 & §3.3）。
	TestEqual(TEXT("BC4 -> R32G32_UINT"), static_cast<uint8>(FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(PF_BC4)), static_cast<uint8>(PF_R32G32_UINT));
	TestEqual(TEXT("DXT1 -> R32G32_UINT"), static_cast<uint8>(FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(PF_DXT1)), static_cast<uint8>(PF_R32G32_UINT));
	TestEqual(TEXT("BC5 -> R32G32B32A32_UINT"), static_cast<uint8>(FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(PF_BC5)), static_cast<uint8>(PF_R32G32B32A32_UINT));
	TestEqual(TEXT("BC7 -> R32G32B32A32_UINT"), static_cast<uint8>(FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(PF_BC7)), static_cast<uint8>(PF_R32G32B32A32_UINT));
	TestEqual(TEXT("BGRA8 -> Unknown"), static_cast<uint8>(FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(PF_B8G8R8A8)), static_cast<uint8>(PF_Unknown));

	TestTrue(TEXT("BC4 is 64-bit block"), FNTCVTLayerLayout::Is64BitBlockFormat(PF_BC4));
	TestFalse(TEXT("BC7 is 128-bit block"), FNTCVTLayerLayout::Is64BitBlockFormat(PF_BC7));

	// 4. LayerMask 裁剪到有效层数。
	TestEqual(TEXT("3 layers, mask 0xFF -> 0x07"), static_cast<int32>(FNTCVTLayerLayout::ClampLayerMask(3, 0xFF)), 0x07);
	TestEqual(TEXT("3 layers, mask 0x05 -> 0x05"), static_cast<int32>(FNTCVTLayerLayout::ClampLayerMask(3, 0x05)), 0x05);
	TestEqual(TEXT("8 layers, mask 0xFF -> 0xFF"), static_cast<int32>(FNTCVTLayerLayout::ClampLayerMask(8, 0xFF)), 0xFF);
	TestEqual(TEXT("0 layers, mask 0xFF -> 0x00"), static_cast<int32>(FNTCVTLayerLayout::ClampLayerMask(0, 0xFF)), 0x00);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
