// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "Materials/MaterialInstanceConstant.h"
#include "Misc/AutomationTest.h"
#include "NTCEditorLibrary.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"
#include "NTCVirtualTextureLayer.h"
#include "RenderingThread.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTEditorBindTest,
	"NTC.VT.Editor.CreateLayersAndMaterialInstance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTEditorBindTest::RunTest(const FString& Parameters)
{
	UNTCTextureSet* TextureSet = LoadObject<UNTCTextureSet>(nullptr, TEXT("/Game/TestPBR/NTC/TS_TestPBR.TS_TestPBR"));
	UMaterialInterface* SourceMI = LoadObject<UMaterialInterface>(nullptr, TEXT("/Game/TestPBR/MI_TestPBR.MI_TestPBR"));
	TestNotNull(TEXT("TS_TestPBR must exist"), TextureSet);
	TestNotNull(TEXT("MI_TestPBR must exist"), SourceMI);
	if (!TextureSet || !SourceMI)
	{
		return false;
	}

	// 使用临时虚拟路径（不落盘保存），验证幂等生成与参数槽位绑定。
	const FString TempFolder = TEXT("/Game/Developers/NTCVTAutoTestTemp");
	const TArray<UNTCVirtualTextureLayer*> FirstPass = UNTCEditorLibrary::CreateVirtualTextureLayersForSet(
		TextureSet, TempFolder, 128, 4, true);
	TestTrue(TEXT("Created at least 3 VT layers for TS_TestPBR"), FirstPass.Num() >= 3);

	const TArray<UNTCVirtualTextureLayer*> SecondPass = UNTCEditorLibrary::CreateVirtualTextureLayersForSet(
		TextureSet, TempFolder, 128, 4, true);
	TestEqual(TEXT("Second call is idempotent and returns same count"), SecondPass.Num(), FirstPass.Num());
	for (int32 Idx = 0; Idx < FirstPass.Num(); ++Idx)
	{
		TestEqual(*FString::Printf(TEXT("Layer %d reused identically"), Idx), SecondPass[Idx], FirstPass[Idx]);
		TestEqual(*FString::Printf(TEXT("Layer %d SlotIndex"), Idx), FirstPass[Idx]->SlotIndex, Idx);
		TestEqual(*FString::Printf(TEXT("Layer %d TextureSet"), Idx), FirstPass[Idx]->TextureSet.Get(), TextureSet);
		TestEqual(*FString::Printf(TEXT("Layer %d GetMaterialType"), Idx), FirstPass[Idx]->GetMaterialType(), MCT_TextureVirtual);
		TestNull(*FString::Printf(TEXT("Layer %d FallbackSourceVT defaults to null to prevent Cook leak"), Idx), FirstPass[Idx]->FallbackSourceVT.Get());
		TestTrue(*FString::Printf(TEXT("Layer %d GetSurfaceWidth > 0"), Idx), FirstPass[Idx]->GetSurfaceWidth() > 0.0f);
		TestTrue(*FString::Printf(TEXT("Layer %d GetSurfaceHeight > 0"), Idx), FirstPass[Idx]->GetSurfaceHeight() > 0.0f);
		TestEqual(*FString::Printf(TEXT("Layer %d GetSurfaceDepth == 0"), Idx), FirstPass[Idx]->GetSurfaceDepth(), 0.0f);
		TestEqual(*FString::Printf(TEXT("Layer %d GetSurfaceArraySize == 0"), Idx), FirstPass[Idx]->GetSurfaceArraySize(), 0u);
	}

	UMaterialInstanceConstant* VTMI = UNTCEditorLibrary::CreateVirtualTextureMaterialInstance(
		SourceMI, TextureSet, TempFolder, TEXT("MI_TestPBR_NTCVT_AutoTest"));
	TestNotNull(TEXT("CreateVirtualTextureMaterialInstance returned valid MI"), VTMI);
	if (VTMI)
	{
		for (int32 Idx = 0; Idx < FirstPass.Num() && Idx < TextureSet->Channels.Num(); ++Idx)
		{
			const FNTCChannelSlot& Slot = TextureSet->Channels[Idx];
			const FName ParamName = Slot.ParameterName.IsNone()
				? NTCDefaultParameterName(Slot.Semantic)
				: Slot.ParameterName;
			UTexture* BoundTex = nullptr;
			const bool bFound = VTMI->GetTextureParameterValue(
				FMaterialParameterInfo(ParamName, Slot.ParameterAssociation, Slot.ParameterLayerIndex),
				BoundTex);
			TestTrue(*FString::Printf(TEXT("Slot %d param '%s' bound on MI"), Idx, *ParamName.ToString()), bFound);
			TestEqual(*FString::Printf(TEXT("Slot %d points to VTL proxy"), Idx), BoundTex, static_cast<UTexture*>(FirstPass[Idx]));
		}
	}

	// 释放测试过程中创建的临时渲染资源，保持统计归零。
	for (UNTCVirtualTextureLayer* Layer : FirstPass)
	{
		if (Layer)
		{
			Layer->ReleaseResource();
		}
	}
	FlushRenderingCommands();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
