// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "NTCEditorLibrary.h"
#include "NTCVTBatchPlanner.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTBatchPlannerTest,
	"NTC.VT.Editor.BatchPlannerDedupAndSplit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTBatchPlannerTest::RunTest(const FString& Parameters)
{
	auto MakeSlot = [](
		const TCHAR* Mat,
		const TCHAR* Param,
		ENTCChannelSemantic Sem,
		int32 Ch,
		const TCHAR* Tex,
		int32 W,
		int32 H,
		EMaterialParameterAssociation Assoc = GlobalParameter,
		int32 LayerIdx = INDEX_NONE)
	{
		FNTCVTMaterialSlotCandidate C;
		C.MaterialPath = Mat;
		C.ParameterName = FName(Param);
		C.Semantic = Sem;
		C.ChannelCount = Ch;
		C.TexturePath = Tex;
		C.Width = W;
		C.Height = H;
		C.Association = Assoc;
		C.LayerIndex = LayerIdx;
		return C;
	};

	TArray<FNTCVTMaterialSlotCandidate> Candidates;

	// 1. 两个不同材质、不同参数名，但引用完全相同的 2K (Albedo + Normal + ORM) -> 应去重为 1 个 PlannedSet。
	Candidates.Add(MakeSlot(TEXT("/Game/MI_A.MI_A"), TEXT("BaseColor"), ENTCChannelSemantic::Albedo, 3, TEXT("/Game/T_Rock_D.T_Rock_D"), 2048, 2048));
	Candidates.Add(MakeSlot(TEXT("/Game/MI_A.MI_A"), TEXT("Normal"), ENTCChannelSemantic::Normal, 3, TEXT("/Game/T_Rock_N.T_Rock_N"), 2048, 2048));
	Candidates.Add(MakeSlot(TEXT("/Game/MI_A.MI_A"), TEXT("ORM"), ENTCChannelSemantic::LinearRGB, 3, TEXT("/Game/T_Rock_ORM.T_Rock_ORM"), 2048, 2048));

	Candidates.Add(MakeSlot(TEXT("/Game/MI_B.MI_B"), TEXT("AlbedoTex"), ENTCChannelSemantic::Albedo, 3, TEXT("/Game/T_Rock_D.T_Rock_D"), 2048, 2048));
	Candidates.Add(MakeSlot(TEXT("/Game/MI_B.MI_B"), TEXT("NormalTex"), ENTCChannelSemantic::Normal, 3, TEXT("/Game/T_Rock_N.T_Rock_N"), 2048, 2048));
	Candidates.Add(MakeSlot(TEXT("/Game/MI_B.MI_B"), TEXT("PackedORM"), ENTCChannelSemantic::LinearRGB, 3, TEXT("/Game/T_Rock_ORM.T_Rock_ORM"), 2048, 2048));

	// 2. 4x4 占位小图应被过滤。
	Candidates.Add(MakeSlot(TEXT("/Game/MI_A.MI_A"), TEXT("DefaultWhite"), ENTCChannelSemantic::Albedo, 3, TEXT("/Game/T_DefaultWhite.T_DefaultWhite"), 4, 4));

	// 3. 多层复杂材质（模拟 M_Walls）：同 2K 分辨率 6 张 3 通道贴图 = 18 通道 > 16 上限 -> 应自动拆分为 2 个 Set（15ch + 3ch）。
	for (int32 Layer = 0; Layer < 2; ++Layer)
	{
		Candidates.Add(MakeSlot(TEXT("/Game/MI_Walls.MI_Walls"), TEXT("BaseColor"), ENTCChannelSemantic::Albedo, 3,
			*FString::Printf(TEXT("/Game/T_Wall_L%d_D.T_Wall_L%d_D"), Layer, Layer), 2048, 2048, LayerParameter, Layer));
		Candidates.Add(MakeSlot(TEXT("/Game/MI_Walls.MI_Walls"), TEXT("Normal"), ENTCChannelSemantic::Normal, 3,
			*FString::Printf(TEXT("/Game/T_Wall_L%d_N.T_Wall_L%d_N"), Layer, Layer), 2048, 2048, LayerParameter, Layer));
		Candidates.Add(MakeSlot(TEXT("/Game/MI_Walls.MI_Walls"), TEXT("ORM"), ENTCChannelSemantic::LinearRGB, 3,
			*FString::Printf(TEXT("/Game/T_Wall_L%d_ORM.T_Wall_L%d_ORM"), Layer, Layer), 2048, 2048, LayerParameter, Layer));
	}

	// 4. 单独一张 1 通道 Mask（低于 MinChannelsPerSet=3）-> 应被跳过不建 Set。
	Candidates.Add(MakeSlot(TEXT("/Game/MI_MaskOnly.MI_MaskOnly"), TEXT("Mask"), ENTCChannelSemantic::Roughness, 1, TEXT("/Game/T_SingleMask.T_SingleMask"), 1024, 1024));

	FNTCVTBatchPlanConfig Config;
	Config.MaxChannelsPerSet = 16;
	Config.MaxSlotsPerSet = 8;
	Config.MinChannelsPerSet = 3;
	Config.MinTextureDimension = 512;

	const FNTCVTBatchPlanResult Plan = FNTCVTBatchPlanner::BuildPlan(Candidates, Config);

	TestEqual(TEXT("Skipped 1 small placeholder slot"), Plan.SkippedSmallSlots, 1);
	TestEqual(TEXT("Skipped 1 low-benefit single-channel chunk"), Plan.SkippedLowBenefitChunks, 1);
	TestEqual(TEXT("Split 18-channel wall material into 1 extra chunk"), Plan.SplitChunks, 1);
	// 1 个共享 Rock Set + 2 个拆分后的 Wall Set = 3 个 PlannedSet。
	TestEqual(TEXT("Total PlannedSets == 3"), Plan.PlannedSets.Num(), 3);
	TestEqual(TEXT("EligibleMaterials == 3 (MI_A, MI_B, MI_Walls)"), Plan.EligibleMaterials, 3);
	TestEqual(TEXT("UniqueSourceTextures == 9 (3 rock + 6 wall)"), Plan.UniqueSourceTextures, 9);
	// MI_A(3) + MI_B(3) + MI_Walls(6) = 12 个参数覆写。
	TestEqual(TEXT("MaterialOverrides == 12"), Plan.MaterialOverrides.Num(), 12);

	for (const FNTCVTPlannedSet& Set : Plan.PlannedSets)
	{
		TestTrue(TEXT("Every PlannedSet respects MaxChannelsPerSet <= 16"), Set.TotalChannels <= 16);
		TestTrue(TEXT("Every PlannedSet respects MaxSlotsPerSet <= 8"), Set.Slots.Num() <= 8);
	}

	// 验证 MI_A 与 MI_B 指向同一个 PlannedSetIndex。
	int32 SetIdxA = INDEX_NONE;
	int32 SetIdxB = INDEX_NONE;
	for (const FNTCVTPlannedMaterialOverride& Ov : Plan.MaterialOverrides)
	{
		if (Ov.MaterialPath == TEXT("/Game/MI_A.MI_A"))
		{
			SetIdxA = Ov.PlannedSetIndex;
		}
		else if (Ov.MaterialPath == TEXT("/Game/MI_B.MI_B"))
		{
			SetIdxB = Ov.PlannedSetIndex;
		}
	}
	TestTrue(TEXT("MI_A and MI_B deduplicated onto same PlannedSet"), SetIdxA != INDEX_NONE && SetIdxA == SetIdxB);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTDerelictCorridorDryRunTest,
	"NTC.VT.Editor.DerelictCorridorDryRun",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTDerelictCorridorDryRunTest::RunTest(const FString& Parameters)
{
	const FNTCPlanAVTBatchReport Report = UNTCEditorLibrary::ConvertFolderToPlanAVT(
		TEXT("/Game/DerelictCorridor"),
		TEXT("/Game/DerelictCorridor/NTC_VT"),
		/*bDryRun=*/true);

	TestTrue(TEXT("DryRun flag preserved"), Report.bDryRun);
	TestEqual(TEXT("DryRun creates zero sets"), Report.CreatedOrUpdatedSets, 0);
	TestEqual(TEXT("DryRun replaces zero slots"), Report.ReplacedMaterialSlots, 0);
	if (Report.ScannedMaterials > 0)
	{
		TestTrue(TEXT("DerelictCorridor has eligible or already-bound VT materials"),
			Report.EligibleMaterials > 0 || Report.AlreadyBoundVTSlots > 0);
		if (Report.EligibleMaterials > 0)
		{
			TestTrue(TEXT("DerelictCorridor plans at least 1 NTC TextureSet"), Report.PlannedTextureSets > 0);
			TestTrue(TEXT("DerelictCorridor matches unique VT source textures"), Report.UniqueVTSourceTextures > 0);
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
