// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/AutomationTest.h"
#include "NTCVTLatencyTracker.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTLatencyTrackerTest,
	"NTC.VT.LatencyTracker.PercentilesAndRingBuffer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTLatencyTrackerTest::RunTest(const FString& Parameters)
{
	// 1. 空窗口返回全 0。
	FNTCVTLatencyTracker Tracker(/*InWindowCapacity=*/100, /*InMaxPendingEntries=*/3);
	const FNTCVTLatencySummary EmptySummary = Tracker.ComputeSummary();
	TestEqual(TEXT("Empty sample count == 0"), EmptySummary.SampleCount, 0);
	TestEqual(TEXT("Empty P50 == 0"), EmptySummary.P50Ms, 0.0);

	// 2. 同一页 Pending/Saturated 重试不得覆盖首次缺页时间。
	const FNTCVTPageKey KeyA{ 1ull, 10ull, 0u };
	Tracker.RecordPageMiss(KeyA, 10.000);
	Tracker.RecordPageMiss(KeyA, 10.015);
	Tracker.RecordPageMiss(KeyA, 10.025);
	TestTrue(TEXT("RecordPageReady matches first miss"), Tracker.RecordPageReady(KeyA, 10.030));
	TestFalse(TEXT("Duplicate RecordPageReady without new miss returns false"), Tracker.RecordPageReady(KeyA, 10.040));
	TestEqual(TEXT("Single sample preserves first miss delta (30ms)"), FMath::RoundToInt32(Tracker.ComputeSummary().P50Ms), 30);

	// 3. Pending 表上限淘汰最老项，防相机飞离泄漏。
	Tracker.Reset();
	const FNTCVTPageKey P1{ 1ull, 1ull, 0u };
	const FNTCVTPageKey P2{ 1ull, 2ull, 0u };
	const FNTCVTPageKey P3{ 1ull, 3ull, 0u };
	const FNTCVTPageKey P4{ 1ull, 4ull, 0u };
	Tracker.RecordPageMiss(P1, 1.0);
	Tracker.RecordPageMiss(P2, 2.0);
	Tracker.RecordPageMiss(P3, 3.0);
	Tracker.RecordPageMiss(P4, 4.0);
	TestEqual(TEXT("Pending count capped at MaxPendingEntries"), Tracker.GetPendingCount(), 3);
	TestFalse(TEXT("Oldest pending entry evicted"), Tracker.RecordPageReady(P1, 5.0));
	TestTrue(TEXT("Newer pending entry kept"), Tracker.RecordPageReady(P2, 5.0));

	// 4. 100 个样本（1ms..100ms）验证 P50 / P95 / P99 / Max 与环形窗口覆盖。
	Tracker.Reset();
	for (int32 i = 1; i <= 100; ++i)
	{
		const FNTCVTPageKey Key{ 2ull, static_cast<uint64>(i), 1u };
		Tracker.RecordPageMiss(Key, 100.0);
		Tracker.RecordPageReady(Key, 100.0 + static_cast<double>(i) * 0.001);
	}
	const FNTCVTLatencySummary Summary100 = Tracker.ComputeSummary();
	TestEqual(TEXT("SampleCount == 100"), Summary100.SampleCount, 100);
	TestEqual(TEXT("P50 == 50ms"), FMath::RoundToInt32(Summary100.P50Ms), 50);
	TestEqual(TEXT("P95 == 95ms"), FMath::RoundToInt32(Summary100.P95Ms), 95);
	TestEqual(TEXT("P99 == 99ms"), FMath::RoundToInt32(Summary100.P99Ms), 99);
	TestEqual(TEXT("Max == 100ms"), FMath::RoundToInt32(Summary100.MaxMs), 100);

	// 环形覆盖：再写入 100 个 5ms 样本，窗口内应全部变为 5ms。
	for (int32 i = 1; i <= 100; ++i)
	{
		const FNTCVTPageKey Key{ 3ull, static_cast<uint64>(i), 0u };
		Tracker.RecordPageMiss(Key, 200.0);
		Tracker.RecordPageReady(Key, 200.005);
	}
	const FNTCVTLatencySummary RingSummary = Tracker.ComputeSummary();
	TestEqual(TEXT("Ring buffer caps SampleCount at 100"), RingSummary.SampleCount, 100);
	TestEqual(TEXT("Ring buffer overwrote old samples (P99 == 5ms)"), FMath::RoundToInt32(RingSummary.P99Ms), 5);
	TestEqual(TEXT("Ring buffer overwrote old samples (Max == 5ms)"), FMath::RoundToInt32(RingSummary.MaxMs), 5);

	// 5. Reset 清零。
	Tracker.Reset();
	TestEqual(TEXT("Reset clears samples"), Tracker.GetSampleCount(), 0);
	TestEqual(TEXT("Reset clears pending"), Tracker.GetPendingCount(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
