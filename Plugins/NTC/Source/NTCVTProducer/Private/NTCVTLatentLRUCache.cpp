// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTLatentLRUCache.h"

FNTCVTLatentLRUCache::FNTCVTLatentLRUCache(int64 InBudgetBytes)
	: BudgetBytes(FMath::Max<int64>(0, InBudgetBytes))
{
}

void FNTCVTLatentLRUCache::SetBudgetBytes(int64 InBudgetBytes, TArray<FNTCVTLatentCacheKey>& OutEvicted)
{
	BudgetBytes = FMath::Max<int64>(0, InBudgetBytes);
	EvictToBudget(nullptr, OutEvicted);
}

void FNTCVTLatentLRUCache::InsertOrUpdate(
	const FNTCVTLatentCacheKey& Key,
	int64 SizeBytes,
	uint64 CurrentFrame,
	bool bPinned,
	TArray<FNTCVTLatentCacheKey>& OutEvicted)
{
	const int64 ClampedSize = FMath::Max<int64>(0, SizeBytes);
	if (FEntry* Existing = Entries.Find(Key))
	{
		ResidentBytes -= Existing->SizeBytes;
		Existing->SizeBytes = ClampedSize;
		Existing->LastUsedFrame = CurrentFrame;
		Existing->bPinned = Existing->bPinned || bPinned;
		ResidentBytes += ClampedSize;
	}
	else
	{
		FEntry NewEntry;
		NewEntry.SizeBytes = ClampedSize;
		NewEntry.LastUsedFrame = CurrentFrame;
		NewEntry.bPinned = bPinned;
		Entries.Add(Key, NewEntry);
		ResidentBytes += ClampedSize;
	}

	EvictToBudget(&Key, OutEvicted);
}

bool FNTCVTLatentLRUCache::Touch(const FNTCVTLatentCacheKey& Key, uint64 CurrentFrame)
{
	if (FEntry* Existing = Entries.Find(Key))
	{
		Existing->LastUsedFrame = CurrentFrame;
		return true;
	}
	return false;
}

bool FNTCVTLatentLRUCache::Remove(const FNTCVTLatentCacheKey& Key)
{
	FEntry Removed;
	if (Entries.RemoveAndCopyValue(Key, Removed))
	{
		ResidentBytes = FMath::Max<int64>(0, ResidentBytes - Removed.SizeBytes);
		return true;
	}
	return false;
}

int32 FNTCVTLatentLRUCache::RemoveProducer(uint64 ProducerId)
{
	int32 RemovedCount = 0;
	for (auto It = Entries.CreateIterator(); It; ++It)
	{
		if (It.Key().ProducerId == ProducerId)
		{
			ResidentBytes = FMath::Max<int64>(0, ResidentBytes - It.Value().SizeBytes);
			It.RemoveCurrent();
			++RemovedCount;
		}
	}
	return RemovedCount;
}

void FNTCVTLatentLRUCache::Reset()
{
	Entries.Reset();
	ResidentBytes = 0;
}

void FNTCVTLatentLRUCache::EvictToBudget(const FNTCVTLatentCacheKey* ProtectedKey, TArray<FNTCVTLatentCacheKey>& OutEvicted)
{
	while (ResidentBytes > BudgetBytes)
	{
		bool bFoundVictim = false;
		FNTCVTLatentCacheKey VictimKey;
		uint64 OldestFrame = MAX_uint64;

		for (const TPair<FNTCVTLatentCacheKey, FEntry>& Pair : Entries)
		{
			if (Pair.Value.bPinned)
			{
				continue;
			}
			if (ProtectedKey && Pair.Key == *ProtectedKey)
			{
				continue;
			}
			if (!bFoundVictim || Pair.Value.LastUsedFrame < OldestFrame)
			{
				bFoundVictim = true;
				VictimKey = Pair.Key;
				OldestFrame = Pair.Value.LastUsedFrame;
			}
		}

		if (!bFoundVictim)
		{
			break;
		}

		Remove(VictimKey);
		OutEvicted.Add(VictimKey);
	}
}
