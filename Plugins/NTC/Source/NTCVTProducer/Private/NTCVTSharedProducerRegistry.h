// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "NTCTextureSet.h"
#include "NTCVTFinalizer.h"
#include "NTCVTLatencyTracker.h"
#include "NTCVTLatentLRUCache.h"
#include "NTCVTPayloadLoader.h"
#include "NTCVTProducerModule.h"
#include "RHI.h"
#include "Templates/Atomic.h"
#include "UObject/WeakObjectPtr.h"
#include "VirtualTexturing.h"

class FNTCVirtualTextureProducer;

struct FNTCVTSharedProducerKey
{
	TWeakObjectPtr<const UNTCTextureSet> TextureSet;
	// 将源签名哈希与载荷字节数纳入 Key，确保原位重训/热重载 .ntc 时自动失效旧 GPU Latent/Weights。
	uint32 PayloadSignatureHash = 0;
	int64 PayloadSize = 0;
	uint32 TileSize = 128;
	uint32 TileBorderSize = 4;
	bool bWrapBorder = true;
	bool bUseBlockCompression = true;
	bool bLazyLatentStreaming = true;

	bool operator==(const FNTCVTSharedProducerKey& Other) const
	{
		return TextureSet == Other.TextureSet
			&& PayloadSignatureHash == Other.PayloadSignatureHash
			&& PayloadSize == Other.PayloadSize
			&& TileSize == Other.TileSize
			&& TileBorderSize == Other.TileBorderSize
			&& bWrapBorder == Other.bWrapBorder
			&& bUseBlockCompression == Other.bUseBlockCompression
			&& bLazyLatentStreaming == Other.bLazyLatentStreaming;
	}

	friend uint32 GetTypeHash(const FNTCVTSharedProducerKey& Key)
	{
		uint32 Hash = ::GetTypeHash(Key.TextureSet);
		Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSignatureHash));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.PayloadSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.TileSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.TileBorderSize));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bWrapBorder));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bUseBlockCompression));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.bLazyLatentStreaming));
		return Hash;
	}
};

struct FNTCVTSharedProducerEntry
{
	uint64 ProducerId = 0;
	FVirtualTextureProducerHandle ProducerHandle;
	FNTCVirtualTextureProducer* ProducerPtr = nullptr;
	FTextureRHIRef LatentTextureRHI;
	FShaderResourceViewRHIRef LatentSRV;
	FBufferRHIRef WeightsBufferRHI;
	FShaderResourceViewRHIRef WeightsSRV;
	int32 LatentWidth = 0;
	int32 LatentHeight = 0;
	int32 LatentArraySize = 1;
	int32 LatentMipLevels = 1;
	int32 PinnedStartMip = 0;
	/** 按需流送模式下保留压缩态 .ntc 字节，供后台线程池安全只读解压单 Mip（不触碰 UObject）。 */
	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> CompressedPayload;
	int64 LatentAllocatedBytes = 0;
	int64 WeightsAllocatedBytes = 0;
	int64 CompressedPayloadBytes = 0;
	int32 RefCount = 0;
};

class FNTCVTSharedProducerRegistry
{
public:
	static FNTCVTSharedProducerRegistry& Get();

	static void ScheduleAsyncLatentMipLoad(
		const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
		int32 NeuralMip);

	FVirtualTextureProducerHandle AcquireOrCreate(
		FRHICommandListBase& RHICmdList,
		const FNTCVTSharedProducerKey& Key,
		const FName ProducerName,
		FNTCVTParsedPayload& InOutPayload,
		const TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe>& CompressedPayload,
		const TArray<FNTCVTLayerRuntimeDesc>& Layers,
		uint32 NumTilesX,
		uint32 NumTilesY,
		uint32 MaxLevel,
		int32 InitialResidentStartMip);

	void OnAsyncLatentMipReady(
		const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
		int32 NeuralMip,
		TArray<FNTCVTLatentSlice>&& Slices);

	void OnAsyncLatentMipFailed(
		const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
		int32 NeuralMip,
		const FString& Error);

	bool TryConsumeGlobalPageBudget(uint32 CurrentFrame, int32 GlobalMaxPagesPerFrame);
	void TouchCache(uint64 ProducerId, int32 NeuralMip, uint64 CurrentFrame);
	void RecordPageMiss(uint64 ProducerId, uint8 VLevel, uint64 VAddress);
	void RecordPageReady(uint64 ProducerId, uint8 VLevel, uint64 VAddress);
	void RecordPendingResponse();
	void RecordSaturatedResponse();
	void Release(const FNTCVTSharedProducerKey& Key);
	void ShutdownAll();

#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> FindEntryByHandleForTest(
		const FVirtualTextureProducerHandle& Handle) const;
#endif

	void GetStats(FNTCVTRuntimeStats& OutStats) const;
	void ResetStats();

private:
	void DestroyEntryOnRenderThread(const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry);
	void ApplyEvictionsOnRenderThread(const TArray<FNTCVTLatentCacheKey>& Evicted);
	void SyncBudgetAndRegisterMips(
		const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry,
		int32 StartMip,
		int32 EndMip,
		bool bPinned);
	void PublishAtomicStatsLocked();

	mutable FCriticalSection RegistryMutex;
	mutable FCriticalSection LatencyMutex;
	FNTCVTLatencyTracker LatencyTracker;
	uint64 NextProducerId = 0;
	uint32 GlobalBudgetFrameNumber = MAX_uint32;
	int32 GlobalPagesDispatchedThisFrame = 0;
	FNTCVTLatentLRUCache LatentCache;
	TMap<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> Entries;
	TMap<uint64, TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> EntriesById;
	TAtomic<int32> AtomicActiveProducers{ 0 };
	TAtomic<int64> AtomicLatentResidentBytes{ 0 };
	TAtomic<int32> AtomicLatentEntryCount{ 0 };
	TAtomic<int64> AtomicLatentAllocatedVRAMBytes{ 0 };
	TAtomic<int64> AtomicWeightsAllocatedVRAMBytes{ 0 };
	TAtomic<int64> AtomicCompressedPayloadRAMBytes{ 0 };
	TAtomic<uint64> PagesProducedTotal{ 0 };
	TAtomic<uint64> LatentMipsLoadedTotal{ 0 };
	TAtomic<uint64> LatentMipsEvictedTotal{ 0 };
	TAtomic<uint64> PendingResponsesTotal{ 0 };
	TAtomic<uint64> SaturatedResponsesTotal{ 0 };
};
