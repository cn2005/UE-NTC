// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"

/**
 * Latent LRU 缓存条目的唯一键：(ProducerId, NeuralMip)。
 */
struct NTCVTPRODUCER_API FNTCVTLatentCacheKey
{
	uint64 ProducerId = 0;
	int32 NeuralMip = 0;

	bool operator==(const FNTCVTLatentCacheKey& Other) const
	{
		return ProducerId == Other.ProducerId && NeuralMip == Other.NeuralMip;
	}
};

inline uint32 GetTypeHash(const FNTCVTLatentCacheKey& Key)
{
	return HashCombine(::GetTypeHash(Key.ProducerId), ::GetTypeHash(Key.NeuralMip));
}

/**
 * 方案 A M2：全局 Latent 显存预算 LRU 管理器（纯 C++，按 neuralMip 粒度淘汰）。
 * 对应规格 docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md §3.4（r.NTC.VT.LatentCacheMB）。
 * - 粗分辨率 neuralMip 可标记 bPinned=true 常驻不淘汰；
 * - 细分辨率 neuralMip 超出预算时按最久未使用（最小 LastUsedFrame）淘汰。
 */
class NTCVTPRODUCER_API FNTCVTLatentLRUCache
{
public:
	explicit FNTCVTLatentLRUCache(int64 InBudgetBytes = 256ll * 1024ll * 1024ll);

	/** 更新显存预算上限；若当前已用超出新预算，立即淘汰非 Pinned 最旧条目并输出。 */
	void SetBudgetBytes(int64 InBudgetBytes, TArray<FNTCVTLatentCacheKey>& OutEvicted);

	/** 记录条目已驻留（若已存在则更新帧号与尺寸）；超预算时淘汰非 Pinned 最旧条目（绝不淘汰本次刚插入的 Key）。 */
	void InsertOrUpdate(
		const FNTCVTLatentCacheKey& Key,
		int64 SizeBytes,
		uint64 CurrentFrame,
		bool bPinned,
		TArray<FNTCVTLatentCacheKey>& OutEvicted);

	/** 命中时刷新条目最近访问帧号。 */
	bool Touch(const FNTCVTLatentCacheKey& Key, uint64 CurrentFrame);

	/** 移除单个条目并扣减已用字节数。 */
	bool Remove(const FNTCVTLatentCacheKey& Key);

	/** 移除指定 Producer 的全部条目（Producer 销毁时调用）。 */
	int32 RemoveProducer(uint64 ProducerId);

	void Reset();

	bool Contains(const FNTCVTLatentCacheKey& Key) const { return Entries.Contains(Key); }
	int64 GetBudgetBytes() const { return BudgetBytes; }
	int64 GetResidentBytes() const { return ResidentBytes; }
	int32 GetEntryCount() const { return Entries.Num(); }

private:
	struct FEntry
	{
		int64 SizeBytes = 0;
		uint64 LastUsedFrame = 0;
		bool bPinned = false;
	};

	void EvictToBudget(const FNTCVTLatentCacheKey* ProtectedKey, TArray<FNTCVTLatentCacheKey>& OutEvicted);

	int64 BudgetBytes = 0;
	int64 ResidentBytes = 0;
	TMap<FNTCVTLatentCacheKey, FEntry> Entries;
};
