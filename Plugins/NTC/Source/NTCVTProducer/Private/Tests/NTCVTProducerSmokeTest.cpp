// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "NTCPageDecompressShader.h"
#include "NTCTextureSet.h"
#include "NTCVirtualTextureLayer.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "TextureResource.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTD3D12SmokeTest,
	"NTC.VT.Smoke.D3D12ResourceAndShader",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTD3D12SmokeTest::RunTest(const FString& Parameters)
{
	if (!GDynamicRHI || GDynamicRHI->GetInterfaceType() != ERHIInterfaceType::D3D12)
	{
		AddInfo(TEXT("Skipping D3D12 GPU smoke test under non-D3D12/NullRHI."));
		return true;
	}

	// 1. 验证 P-A1 引擎补丁在真实 D3D12 设备上生效。
	TestTrue(TEXT("PF_B4G4R4A4 must be supported on D3D12"), GPixelFormats[PF_B4G4R4A4].Supported);

	// 2. 验证 FNTCPageDecompressCS（DXC SM6 + LibNTC Inference.hlsli）已真实编入全局 ShaderMap。
	TestTrue(TEXT("D3D12 SM6 feature level required"), GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM6);
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(ERHIFeatureLevel::SM6);
	TestNotNull(TEXT("SM6 GlobalShaderMap must exist"), ShaderMap);
	if (ShaderMap)
	{
		TShaderMapRef<FNTCPageDecompressCS> Shader(ShaderMap);
		TestTrue(TEXT("FNTCPageDecompressCS must be compiled and valid"), Shader.IsValid());
	}

	// 3. 加载真实 2K PBR .ntc 资产，验证 UNTCVirtualTextureLayer -> InitRHI -> Producer 注册与释放全链路。
	UNTCTextureSet* TextureSet = LoadObject<UNTCTextureSet>(nullptr, TEXT("/Game/TestPBR/NTC/TS_TestPBR.TS_TestPBR"));
	TestNotNull(TEXT("TS_TestPBR asset must exist in Host/Content"), TextureSet);
	if (!TextureSet)
	{
		return false;
	}

	UNTCVirtualTextureLayer* Layer = NewObject<UNTCVirtualTextureLayer>(GetTransientPackage(), NAME_None, RF_Transient);
	Layer->TextureSet = TextureSet;
	Layer->SlotIndex = 0;
	Layer->TileSize = 128;
	Layer->TileBorderSize = 4;
	Layer->UpdateResource();
	FlushRenderingCommands();

	FTextureResource* BaseRes = Layer->GetResource();
	TestNotNull(TEXT("UNTCVirtualTextureLayer resource must be created"), BaseRes);
	if (BaseRes)
	{
		FVirtualTexture2DResource* VTRes = BaseRes->GetVirtualTexture2DResource();
		TestNotNull(TEXT("Resource must be FVirtualTexture2DResource"), VTRes);
		if (VTRes)
		{
			TestTrue(TEXT("ProducerHandle must be valid after InitRHI"), VTRes->GetProducerHandle().IsValid());
			TestTrue(TEXT("Surface width > 0"), Layer->GetSurfaceWidth() > 0.0f);
			TestTrue(TEXT("Surface height > 0"), Layer->GetSurfaceHeight() > 0.0f);
		}
	}

	// 4. 验证释放路径干净无崩溃。
	Layer->ReleaseResource();
	FlushRenderingCommands();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
