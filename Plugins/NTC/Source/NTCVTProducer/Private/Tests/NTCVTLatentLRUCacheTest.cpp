// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "Misc/AutomationTest.h"
#include "NTCVTLatentLRUCache.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTLatentLRUCacheTest,
	"NTC.VT.LatentLRU.BudgetEvictionAndPinning",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTLatentLRUCacheTest::RunTest(const FString& Parameters)
{
	// 预算设为 1000 字节。
	FNTCVTLatentLRUCache Cache(1000);
	TArray<FNTCVTLatentCacheKey> Evicted;

	const FNTCVTLatentCacheKey P1Coarse{ 1, 6 }; // Pinned 粗层，100B
	const FNTCVTLatentCacheKey P1Fine0{ 1, 0 };  // 非 Pinned 细层，500B
	const FNTCVTLatentCacheKey P2Fine0{ 2, 0 };  // 非 Pinned 细层，400B
	const FNTCVTLatentCacheKey P3Fine0{ 3, 0 };  // 非 Pinned 细层，450B

	// 1. 插入 Pinned 100B + P1Fine0 500B + P2Fine0 400B = 1000B，刚好不超预算。
	Cache.InsertOrUpdate(P1Coarse, 100, /*Frame=*/1, /*bPinned=*/true, Evicted);
	Cache.InsertOrUpdate(P1Fine0, 500, /*Frame=*/2, /*bPinned=*/false, Evicted);
	Cache.InsertOrUpdate(P2Fine0, 400, /*Frame=*/3, /*bPinned=*/false, Evicted);
	TestEqual(TEXT("No eviction at exact budget"), Evicted.Num(), 0);
	TestEqual(TEXT("ResidentBytes == 1000"), Cache.GetResidentBytes(), 1000ll);

	// 2. Touch P1Fine0 至 Frame=10，使 P2Fine0(Frame=3) 成为最旧非 Pinned 条目。
	TestTrue(TEXT("Touch P1Fine0 succeeds"), Cache.Touch(P1Fine0, /*Frame=*/10));

	// 3. 插入 P3Fine0 (450B) -> 总计 1450B > 1000B；必须先淘汰 P2Fine0(400B)，仍剩 1050B > 1000B，
	//    再淘汰 P1Fine0(500B) 降至 550B <= 1000B；Pinned 的 P1Coarse 与刚插入的 P3Fine0 均保留！
	Evicted.Reset();
	Cache.InsertOrUpdate(P3Fine0, 450, /*Frame=*/11, /*bPinned=*/false, Evicted);
	TestEqual(TEXT("Evicted 2 entries"), Evicted.Num(), 2);
	if (Evicted.Num() == 2)
	{
		TestTrue(TEXT("Oldest P2Fine0 evicted first"), Evicted[0] == P2Fine0);
		TestTrue(TEXT("Second oldest P1Fine0 evicted second"), Evicted[1] == P1Fine0);
	}
	TestTrue(TEXT("Pinned coarse mip survives"), Cache.Contains(P1Coarse));
	TestTrue(TEXT("Newly inserted P3Fine0 survives"), Cache.Contains(P3Fine0));
	TestEqual(TEXT("ResidentBytes == 550"), Cache.GetResidentBytes(), 550ll);

	// 4. 运行期动态缩减预算至 200B -> 淘汰 P3Fine0，仅剩 Pinned P1Coarse (100B)。
	Evicted.Reset();
	Cache.SetBudgetBytes(200, Evicted);
	TestEqual(TEXT("Budget shrink evicted 1 entry"), Evicted.Num(), 1);
	TestFalse(TEXT("P3Fine0 evicted on budget shrink"), Cache.Contains(P3Fine0));
	TestTrue(TEXT("Pinned P1Coarse still survives"), Cache.Contains(P1Coarse));
	TestEqual(TEXT("ResidentBytes == 100"), Cache.GetResidentBytes(), 100ll);

	// 5. Producer 销毁时一次性移除其全部条目（包括 Pinned）。
	const int32 Removed = Cache.RemoveProducer(1);
	TestEqual(TEXT("Removed 1 entry for Producer 1"), Removed, 1);
	TestEqual(TEXT("ResidentBytes == 0"), Cache.GetResidentBytes(), 0ll);
	TestEqual(TEXT("EntryCount == 0"), Cache.GetEntryCount(), 0);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
