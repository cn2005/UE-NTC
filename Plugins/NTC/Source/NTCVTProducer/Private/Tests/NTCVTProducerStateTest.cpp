// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "Misc/AutomationTest.h"
#include "NTCVTProducerState.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace
{
FNTCVTCapabilitySnapshot MakeAllCapableSnapshot()
{
	FNTCVTCapabilitySnapshot S;
	S.bVTProducerEnabled = true;
	S.bIsD3D12 = true;
	S.bSupportsSM64 = true;
	S.bSupportsB4G4R4A4 = true;
	S.bLibNTCLoaded = true;
	S.bHasValidNtcPayload = true;
	S.bHasSourceSVTFallback = false;
	return S;
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTCapabilityPolicyTest,
	"NTC.VT.ProducerState.CapabilityAndPA5Fallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTCapabilityPolicyTest::RunTest(const FString& Parameters)
{
	// 1. 全部能力满足 -> 启用 NTC VT。
	{
		const FNTCVTCapabilityResult Res = FNTCVTCapabilityPolicy::Evaluate(MakeAllCapableSnapshot());
		TestEqual(TEXT("All capable -> UseNTCVT"), static_cast<uint8>(Res.Decision), static_cast<uint8>(ENTCVTFallbackDecision::UseNTCVT));
	}

	// 2. 缺失 D3D12 或 B4G4R4A4，无源 SVT -> 明确报错拒绝（绝不回退 On-Load）。
	{
		FNTCVTCapabilitySnapshot S = MakeAllCapableSnapshot();
		S.bSupportsB4G4R4A4 = false;
		S.bHasSourceSVTFallback = false;
		const FNTCVTCapabilityResult Res = FNTCVTCapabilityPolicy::Evaluate(S);
		TestEqual(TEXT("Missing B4G4R4A4 without source -> Reject"), static_cast<uint8>(Res.Decision), static_cast<uint8>(ENTCVTFallbackDecision::RejectWithError));
		TestFalse(TEXT("Reason should be non-empty"), Res.Reason.IsEmpty());
	}

	// 3. 缺失能力但保留源 SVT -> PA5 回退源 SVT。
	{
		FNTCVTCapabilitySnapshot S = MakeAllCapableSnapshot();
		S.bIsD3D12 = false;
		S.bHasSourceSVTFallback = true;
		const FNTCVTCapabilityResult Res = FNTCVTCapabilityPolicy::Evaluate(S);
		TestEqual(TEXT("Non-D3D12 with source -> FallbackToSourceSVT"), static_cast<uint8>(Res.Decision), static_cast<uint8>(ENTCVTFallbackDecision::FallbackToSourceSVT));
	}

	// 4. CVar 关闭但保留源 SVT -> FallbackToSourceSVT；无源 SVT -> RejectWithError。
	{
		FNTCVTCapabilitySnapshot S = MakeAllCapableSnapshot();
		S.bVTProducerEnabled = false;
		S.bHasSourceSVTFallback = true;
		TestEqual(TEXT("Disabled with source -> Fallback"), static_cast<uint8>(FNTCVTCapabilityPolicy::Evaluate(S).Decision), static_cast<uint8>(ENTCVTFallbackDecision::FallbackToSourceSVT));

		S.bHasSourceSVTFallback = false;
		TestEqual(TEXT("Disabled without source -> Reject"), static_cast<uint8>(FNTCVTCapabilityPolicy::Evaluate(S).Decision), static_cast<uint8>(ENTCVTFallbackDecision::RejectWithError));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTPageRequestGateTest,
	"NTC.VT.ProducerState.RequestGateTransitions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTPageRequestGateTest::RunTest(const FString& Parameters)
{
	FNTCVTPageRequestGate Gate;
	bool bScheduleLoad = false;

	// 1. 未初始化时返回 Invalid，不死锁队列。
	TestEqual(TEXT("Uninitialized -> Invalid"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Invalid));
	TestFalse(TEXT("Uninitialized should not schedule load"), bScheduleLoad);

	Gate.Initialize(/*InMaxLevel=*/4, /*InMaxPagesPerFrame=*/2);

	// 2. 越界 vLevel -> Invalid。
	TestEqual(TEXT("vLevel > MaxLevel -> Invalid"), static_cast<uint8>(Gate.EvaluateRequest(5, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Invalid));

	// 3. Latent 未驻留：首次请求返回 Pending 且触发加载；重复请求返回 Pending 但不重复触发加载。
	TestEqual(TEXT("First miss -> Pending"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Pending));
	TestTrue(TEXT("First miss schedules load"), bScheduleLoad);
	TestTrue(TEXT("NeuralMip 0 marked pending"), Gate.IsNeuralMipPending(0));

	TestEqual(TEXT("Duplicate miss -> Pending"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Pending));
	TestFalse(TEXT("Duplicate miss does not re-schedule"), bScheduleLoad);

	// 4. Latent 驻留后：前 2 页返回 Available，第 3 页触发节流返回 Saturated。
	Gate.MarkNeuralMipResident(0);
	TestTrue(TEXT("NeuralMip 0 resident"), Gate.IsNeuralMipResident(0));
	TestFalse(TEXT("NeuralMip 0 no longer pending"), Gate.IsNeuralMipPending(0));

	TestEqual(TEXT("Page 1 -> Available"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Available));
	TestEqual(TEXT("Page 2 -> Available"), static_cast<uint8>(Gate.EvaluateRequest(1, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Available));
	TestEqual(TEXT("Page 3 -> Saturated"), static_cast<uint8>(Gate.EvaluateRequest(2, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Saturated));
	TestEqual(TEXT("Dispatched count capped at 2"), Gate.GetDispatchedThisFrame(), 2);

	// 5. 新一帧重置配额 -> 再次返回 Available。
	Gate.BeginFrame(/*InMaxPagesPerFrame=*/2);
	TestEqual(TEXT("Next frame -> Available"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Available));

	// 6. 淘汰 NeuralMip 0 后 -> 回到 Pending 并重新触发加载。
	Gate.EvictNeuralMip(0);
	TestEqual(TEXT("Evicted -> Pending"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Pending));
	TestTrue(TEXT("Evicted re-schedules load"), bScheduleLoad);

	// 7. Device Lost -> 始终返回 Invalid，不死锁。
	Gate.MarkDeviceLost();
	TestEqual(TEXT("DeviceLost -> Invalid"), static_cast<uint8>(Gate.EvaluateRequest(0, 0, bScheduleLoad)), static_cast<uint8>(EVTRequestPageStatus::Invalid));
	TestFalse(TEXT("DeviceLost does not schedule load"), bScheduleLoad);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
