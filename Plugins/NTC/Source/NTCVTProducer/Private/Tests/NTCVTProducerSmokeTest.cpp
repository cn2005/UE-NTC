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
#include "VT/CopyCompressShader.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTD3D12SmokeTest,
	"NTC.VT.Smoke.D3D12MultiLayerAndBCn",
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

	// 2. 验证 FNTCPageDecompressCS（M1 多层单次 MLP）与 UE 内建 FCopyCompressCS（BC7/BC5/BC4）均已编入 ShaderMap。
	TestTrue(TEXT("D3D12 SM6 feature level required"), GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM6);
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(ERHIFeatureLevel::SM6);
	TestNotNull(TEXT("SM6 GlobalShaderMap must exist"), ShaderMap);
	if (ShaderMap)
	{
		TShaderMapRef<FNTCPageDecompressCS> DecompressShader(ShaderMap);
		TestTrue(TEXT("FNTCPageDecompressCS must be compiled and valid"), DecompressShader.IsValid());

		FCopyCompressCS::FPermutationDomain BC7Perm;
		BC7Perm.Set<FCopyCompressCS::FSourceTextureSelector>(false);
		BC7Perm.Set<FCopyCompressCS::FDestSrgb>(false);
		BC7Perm.Set<FCopyCompressCS::FCompressionFormatDim>(FCopyCompressCS::GetCompressionPermutation(PF_BC7));
		TShaderMapRef<FCopyCompressCS> CompressShader(ShaderMap, BC7Perm);
		TestTrue(TEXT("Exported UE FCopyCompressCS (BC7) must be valid"), CompressShader.IsValid());
	}

	// 3. 加载真实 2K 5 通道 PBR .ntc 资产，创建 3 个槽位代理（Slot 0/1/2），验证：
	//    - 共享同一个 FVirtualTextureProducerHandle（单 Producer，不重复上传 Latent/Weights）
	//    - P-A2 GetProducerLayerIndex() 分别返回 0, 1, 2
	//    - 物理池格式走 BCn（非 BGRA8）
	UNTCTextureSet* TextureSet = LoadObject<UNTCTextureSet>(nullptr, TEXT("/Game/TestPBR/NTC/TS_TestPBR.TS_TestPBR"));
	TestNotNull(TEXT("TS_TestPBR asset must exist in Host/Content"), TextureSet);
	if (!TextureSet)
	{
		return false;
	}

	TArray<UNTCVirtualTextureLayer*> Layers;
	TArray<FVirtualTextureProducerHandle> Handles;
	for (int32 Slot = 0; Slot < 3; ++Slot)
	{
		UNTCVirtualTextureLayer* Layer = NewObject<UNTCVirtualTextureLayer>(GetTransientPackage(), NAME_None, RF_Transient);
		Layer->TextureSet = TextureSet;
		Layer->SlotIndex = Slot;
		Layer->TileSize = 128;
		Layer->TileBorderSize = 4;
		Layer->UpdateResource();
		Layers.Add(Layer);
	}
	FlushRenderingCommands();

	for (int32 Slot = 0; Slot < 3; ++Slot)
	{
		FTextureResource* BaseRes = Layers[Slot]->GetResource();
		TestNotNull(*FString::Printf(TEXT("Layer %d resource created"), Slot), BaseRes);
		if (!BaseRes)
		{
			continue;
		}
		FVirtualTexture2DResource* VTRes = BaseRes->GetVirtualTexture2DResource();
		TestNotNull(*FString::Printf(TEXT("Layer %d is FVirtualTexture2DResource"), Slot), VTRes);
		if (!VTRes)
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("Layer %d GetProducerLayerIndex"), Slot), static_cast<int32>(VTRes->GetProducerLayerIndex()), Slot);
		TestTrue(*FString::Printf(TEXT("Layer %d ProducerHandle valid"), Slot), VTRes->GetProducerHandle().IsValid());
		TestTrue(*FString::Printf(TEXT("Layer %d uses BCn physical pool format"), Slot), IsBlockCompressedFormat(VTRes->GetFormat(0)));
		Handles.Add(VTRes->GetProducerHandle());
	}

	TestEqual(TEXT("All 3 layers produced handles"), Handles.Num(), 3);
	if (Handles.Num() == 3)
	{
		TestTrue(TEXT("Slot 0 and Slot 1 share the same ProducerHandle"), Handles[0] == Handles[1]);
		TestTrue(TEXT("Slot 0 and Slot 2 share the same ProducerHandle"), Handles[0] == Handles[2]);
	}

	// 4. 逐个释放：释放前 2 个后最后一个仍有效，全部释放干净无崩溃。
	Layers[0]->ReleaseResource();
	Layers[1]->ReleaseResource();
	FlushRenderingCommands();
	FTextureResource* RemainingBase = Layers[2]->GetResource();
	FVirtualTexture2DResource* RemainingVT = RemainingBase ? RemainingBase->GetVirtualTexture2DResource() : nullptr;
	TestNotNull(TEXT("Last remaining layer VT resource still exists"), RemainingVT);
	if (RemainingVT)
	{
		TestTrue(TEXT("Last remaining layer handle still valid"), RemainingVT->GetProducerHandle().IsValid());
	}

	Layers[2]->ReleaseResource();
	FlushRenderingCommands();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
