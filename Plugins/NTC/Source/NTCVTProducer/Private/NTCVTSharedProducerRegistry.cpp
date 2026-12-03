// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTSharedProducerRegistry.h"

#include "Async/Async.h"
#include "EngineModule.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeLock.h"
#include "Modules/ModuleManager.h"
#include "NTCVTLayerLayout.h"
#include "NTCVTProducer.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "VirtualTextureEnum.h"

namespace
{
constexpr int32 kBgra4BytesPerPixel = 2;

int64 ComputeLatentMipBytes(int32 BaseLatentW, int32 BaseLatentH, int32 ArraySize, int32 Mip)
{
	const int32 W = FMath::Max(BaseLatentW >> FMath::Min(Mip, 30), 1);
	const int32 H = FMath::Max(BaseLatentH >> FMath::Min(Mip, 30), 1);
	return static_cast<int64>(W) * static_cast<int64>(H) * static_cast<int64>(FMath::Max(ArraySize, 1)) * kBgra4BytesPerPixel;
}

int64 ComputeTotalLatentChainBytes(int32 BaseLatentW, int32 BaseLatentH, int32 ArraySize, int32 MipLevels)
{
	int64 Total = 0;
	for (int32 Mip = 0; Mip < FMath::Max(MipLevels, 1); ++Mip)
	{
		Total += ComputeLatentMipBytes(BaseLatentW, BaseLatentH, ArraySize, Mip);
	}
	return Total;
}

void UploadLatentSlicesOnRenderThread(FRHITexture* LatentTexture, const TArray<FNTCVTLatentSlice>& Slices)
{
	check(IsInRenderingThread());
	if (!LatentTexture)
	{
		return;
	}
	// UE 5.8 中 LockTexture/UnlockTexture 定义在 FRHICommandListImmediate 上，渲染线程可直接获取立即命令列表。
	FRHICommandListImmediate& ImmCmdList = FRHICommandListImmediate::Get();
	for (const FNTCVTLatentSlice& Slice : Slices)
	{
		const FRHILockTextureArgs LockArgs = FRHILockTextureArgs::Lock2DArray(
			LatentTexture,
			static_cast<uint32>(Slice.ArrayLayer),
			static_cast<uint32>(Slice.MipLevel),
			RLM_WriteOnly,
			/*bLockWithinMiptail=*/false);
		const FRHILockTextureResult LockResult = ImmCmdList.LockTexture(LockArgs);
		if (LockResult.Data)
		{
			const int32 RowBytes = Slice.Width * kBgra4BytesPerPixel;
			for (int32 Row = 0; Row < Slice.Height; ++Row)
			{
				const int64 SrcOffset = static_cast<int64>(Row) * Slice.RowPitch;
				if (SrcOffset + RowBytes <= Slice.Bytes.Num())
				{
					FMemory::Memcpy(
						static_cast<uint8*>(LockResult.Data) + static_cast<int64>(Row) * LockResult.Stride,
						Slice.Bytes.GetData() + SrcOffset,
						RowBytes);
				}
			}
			ImmCmdList.UnlockTexture(LockArgs);
		}
	}
}
} // namespace

FNTCVTSharedProducerRegistry& FNTCVTSharedProducerRegistry::Get()
{
	static FNTCVTSharedProducerRegistry Instance;
	return Instance;
}

void FNTCVTSharedProducerRegistry::ScheduleAsyncLatentMipLoad(
	const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
	int32 NeuralMip)
{
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin();
	if (!Entry.IsValid() || !Entry->CompressedPayload.IsValid())
	{
		const FString ErrorMsg = TEXT("Missing compressed payload for async latent load");
		if (IsInRenderingThread())
		{
			FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, ErrorMsg);
		}
		else
		{
			ENQUEUE_RENDER_COMMAND(NTCVTAsyncLatentMipMissingPayload)(
				[WeakEntry, NeuralMip, ErrorMsg](FRHICommandListImmediate&)
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, ErrorMsg);
				});
		}
		return;
	}

	TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe> PayloadCopy = Entry->CompressedPayload;
	// 严格遵守 A-M6：仅在后台线程池执行 CPU GDeflate 解压，完成后切回渲染线程执行 RHI 上传。
	Async(EAsyncExecution::ThreadPool, [WeakEntry, PayloadCopy, NeuralMip]()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(NTCVT_AsyncDecompressLatentMip);
		TArray<FNTCVTLatentSlice> Slices;
		FString Error;
		const bool bOk = NTCVTDecompressLatentMip(*PayloadCopy, NeuralMip, Slices, Error);

		ENQUEUE_RENDER_COMMAND(NTCVTUploadAsyncLatentMip)(
			[WeakEntry, NeuralMip, bOk, Slices = MoveTemp(Slices), Error = MoveTemp(Error)](FRHICommandListImmediate&) mutable
			{
				if (bOk)
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipReady(WeakEntry, NeuralMip, MoveTemp(Slices));
				}
				else
				{
					FNTCVTSharedProducerRegistry::Get().OnAsyncLatentMipFailed(WeakEntry, NeuralMip, Error);
				}
			});
	});
}

FVirtualTextureProducerHandle FNTCVTSharedProducerRegistry::AcquireOrCreate(
	FRHICommandListBase& RHICmdList,
	const FNTCVTSharedProducerKey& Key,
	const FName ProducerName,
	FNTCVTParsedPayload& InOutPayload,
	const TSharedPtr<TArray<uint8>, ESPMode::ThreadSafe>& CompressedPayload,
	const TArray<FNTCVTLayerRuntimeDesc>& Layers,
	uint32 NumTilesX,
	uint32 NumTilesY,
	uint32 MaxLevel,
	int32 InitialResidentStartMip)
{
	check(IsInRenderingThread());

	uint64 AllocatedProducerId = 0;
	{
		FScopeLock Lock(&RegistryMutex);
		if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* Existing = Entries.Find(Key))
		{
			(*Existing)->RefCount += 1;
			return (*Existing)->ProducerHandle;
		}
		if (InOutPayload.WeightsBytes.IsEmpty())
		{
			UE_LOG(LogNTCVT, Error, TEXT("Asset=%s Phase=AcquireOrCreate WeightsBytes is empty (resource re-init without payload)."),
				*ProducerName.ToString());
			return FVirtualTextureProducerHandle();
		}
		AllocatedProducerId = ++NextProducerId;
	}

	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = MakeShared<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>();
	Entry->ProducerId = AllocatedProducerId;
	Entry->RefCount = 1;
	Entry->LatentWidth = InOutPayload.LatentWidth;
	Entry->LatentHeight = InOutPayload.LatentHeight;
	Entry->LatentArraySize = InOutPayload.LatentArraySize;
	Entry->LatentMipLevels = InOutPayload.LatentMipLevels;
	Entry->PinnedStartMip = InitialResidentStartMip;
	Entry->CompressedPayload = Key.bLazyLatentStreaming ? CompressedPayload : nullptr;
	Entry->LatentAllocatedBytes = ComputeTotalLatentChainBytes(
		InOutPayload.LatentWidth,
		InOutPayload.LatentHeight,
		InOutPayload.LatentArraySize,
		InOutPayload.LatentMipLevels);
	Entry->WeightsAllocatedBytes = static_cast<int64>(InOutPayload.WeightsBytes.Num());
	Entry->CompressedPayloadBytes = Entry->CompressedPayload.IsValid()
		? static_cast<int64>(Entry->CompressedPayload->Num())
		: 0ll;

	// 1. 创建 PF_B4G4R4A4 Latent Texture2DArray，并上传初始常驻 Mip（按需模式下仅粗层常驻）。
	const FRHITextureCreateDesc LatentDesc = FRHITextureCreateDesc::Create2DArray(
		TEXT("NTC.VT.LatentGrid"),
		InOutPayload.LatentWidth,
		InOutPayload.LatentHeight,
		InOutPayload.LatentArraySize,
		PF_B4G4R4A4)
		.SetNumMips(InOutPayload.LatentMipLevels)
		.SetFlags(ETextureCreateFlags::ShaderResource);

	Entry->LatentTextureRHI = RHICmdList.CreateTexture(LatentDesc);
	UploadLatentSlicesOnRenderThread(Entry->LatentTextureRHI, InOutPayload.LatentSlices);

	Entry->LatentSRV = RHICmdList.CreateShaderResourceView(
		Entry->LatentTextureRHI,
		FRHIViewDesc::CreateTextureSRV().SetDimensionFromTexture(Entry->LatentTextureRHI));

	// 2. 创建并上传 INT8 MLP 权重 ByteAddressBuffer。
	const FRHIBufferCreateDesc WeightsDesc = FRHIBufferCreateDesc::CreateByteAddress(
		TEXT("NTC.VT.Weights"),
		static_cast<uint32>(InOutPayload.WeightsBytes.Num()),
		4)
		.AddUsage(EBufferUsageFlags::ShaderResource | EBufferUsageFlags::Static)
		.SetInitialState(ERHIAccess::SRVMask);

	Entry->WeightsBufferRHI = RHICmdList.CreateBuffer(WeightsDesc);
	if (void* MappedWeights = RHICmdList.LockBuffer(Entry->WeightsBufferRHI, 0, InOutPayload.WeightsBytes.Num(), RLM_WriteOnly))
	{
		FMemory::Memcpy(MappedWeights, InOutPayload.WeightsBytes.GetData(), InOutPayload.WeightsBytes.Num());
		RHICmdList.UnlockBuffer(Entry->WeightsBufferRHI);
	}

	Entry->WeightsSRV = RHICmdList.CreateShaderResourceView(
		Entry->WeightsBufferRHI,
		FRHIViewDesc::CreateBufferSRV().SetType(FRHIViewDesc::EBufferType::Raw));

	// 3. 注册单个多图层 Producer：每层独立 PhysicalGroup（NumPhysicalGroups=NumLayers），
	// 使全场景所有 Producer 的图层汇聚到全引擎仅有的 3 个单层物理池（BC7/BC5/BC4），避免多格式组合导致物理池显存爆炸；
	// 同帧同页的多层缺页请求由 FNTCVirtualTextureFinalizer 按 (VLevel, VAddress) 合并，仍只执行 1 次 MLP 推理。
	const int32 NumLayers = FMath::Min(Layers.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);

	FVTProducerDescription ProducerDesc;
	ProducerDesc.Name = ProducerName;
	ProducerDesc.FullNameHash = GetTypeHash(ProducerName);
	ProducerDesc.bContinuousUpdate = false;
	ProducerDesc.bPersistentHighestMip = true;
	ProducerDesc.Dimensions = 2;
	ProducerDesc.TileSize = Key.TileSize;
	ProducerDesc.TileBorderSize = Key.TileBorderSize;
	ProducerDesc.BlockWidthInTiles = NumTilesX;
	ProducerDesc.BlockHeightInTiles = NumTilesY;
	ProducerDesc.DepthInTiles = 1u;
	ProducerDesc.MaxLevel = MaxLevel;
	ProducerDesc.NumTextureLayers = NumLayers;
	ProducerDesc.NumPhysicalGroups = NumLayers;
	for (int32 LayerIdx = 0; LayerIdx < NumLayers; ++LayerIdx)
	{
		ProducerDesc.LayerFormat[LayerIdx] = Layers[LayerIdx].PhysicalFormat;
		ProducerDesc.LayerFallbackColor[LayerIdx] = Layers[LayerIdx].bIsNormal
			? FLinearColor(0.5f, 0.5f, 1.0f, 1.0f)
			: FLinearColor::Black;
		ProducerDesc.bIsLayerSRGB[LayerIdx] = Layers[LayerIdx].bSRGB;
		ProducerDesc.PhysicalGroupIndex[LayerIdx] = static_cast<uint8>(LayerIdx);
	}
	ProducerDesc.Priority = EVTProducerPriority::Normal;

	FNTCVTSharedProducerInitDesc InitDesc;
	InitDesc.ProducerId = Entry->ProducerId;
	InitDesc.ProducerDesc = ProducerDesc;
	InitDesc.Constants = InOutPayload.Constants;
	InitDesc.LatentSRV = Entry->LatentSRV;
	InitDesc.WeightsSRV = Entry->WeightsSRV;
	InitDesc.Layers = Layers;
	InitDesc.bWrapBorder = Key.bWrapBorder;
	InitDesc.bUseBlockCompression = Key.bUseBlockCompression;
	InitDesc.LatentMipCount = InOutPayload.LatentMipLevels;
	InitDesc.InitialResidentStartMip = InitialResidentStartMip;
	InitDesc.OwnerEntry = Entry;

	FNTCVirtualTextureProducer* Producer = new FNTCVirtualTextureProducer(InitDesc, PagesProducedTotal);
	Entry->ProducerPtr = Producer;
	Entry->ProducerHandle = GetRendererModule().RegisterVirtualTextureProducer(RHICmdList, ProducerDesc, Producer);

	{
		FScopeLock Lock(&RegistryMutex);
		Entries.Add(Key, Entry);
		EntriesById.Add(Entry->ProducerId, Entry);
	}

	// 将初始常驻 Latent Mip 登记入全局 LRU 缓存预算。
	SyncBudgetAndRegisterMips(Entry, InitialResidentStartMip, InOutPayload.LatentMipLevels - 1, /*bPinned=*/true);
	return Entry->ProducerHandle;
}

void FNTCVTSharedProducerRegistry::OnAsyncLatentMipReady(
	const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
	int32 NeuralMip,
	TArray<FNTCVTLatentSlice>&& Slices)
{
	check(IsInRenderingThread());
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin();
	if (!Entry.IsValid() || !Entry->LatentTextureRHI.IsValid() || !Entry->ProducerPtr)
	{
		return;
	}

	UploadLatentSlicesOnRenderThread(Entry->LatentTextureRHI, Slices);
	Entry->ProducerPtr->OnNeuralMipUploaded(NeuralMip);
	LatentMipsLoadedTotal.IncrementExchange();

	const bool bPinned = (NeuralMip >= Entry->PinnedStartMip);
	SyncBudgetAndRegisterMips(Entry, NeuralMip, NeuralMip, bPinned);
}

void FNTCVTSharedProducerRegistry::OnAsyncLatentMipFailed(
	const TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& WeakEntry,
	int32 NeuralMip,
	const FString& Error)
{
	check(IsInRenderingThread());
	if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = WeakEntry.Pin())
	{
		if (Entry->ProducerPtr)
		{
			// 解压失败时清除 Pending 状态，允许后续重试而非永久卡在 Pending。
			Entry->ProducerPtr->OnNeuralMipEvicted(NeuralMip);
		}
	}
	UE_LOG(LogNTCVT, Error, TEXT("Phase=AsyncLatentLoad Mip=%d failed: %s"), NeuralMip, *Error);
}

bool FNTCVTSharedProducerRegistry::TryConsumeGlobalPageBudget(uint32 CurrentFrame, int32 GlobalMaxPagesPerFrame)
{
	FScopeLock Lock(&RegistryMutex);
	if (GlobalBudgetFrameNumber != CurrentFrame)
	{
		GlobalBudgetFrameNumber = CurrentFrame;
		GlobalPagesDispatchedThisFrame = 0;
	}
	if (GlobalPagesDispatchedThisFrame >= FMath::Max(1, GlobalMaxPagesPerFrame))
	{
		return false;
	}
	++GlobalPagesDispatchedThisFrame;
	return true;
}

void FNTCVTSharedProducerRegistry::TouchCache(uint64 ProducerId, int32 NeuralMip, uint64 CurrentFrame)
{
	FScopeLock Lock(&RegistryMutex);
	LatentCache.Touch(FNTCVTLatentCacheKey{ ProducerId, NeuralMip }, CurrentFrame);
}

void FNTCVTSharedProducerRegistry::RecordPageMiss(uint64 ProducerId, uint8 VLevel, uint64 VAddress)
{
	const double NowSeconds = FPlatformTime::Seconds();
	FScopeLock Lock(&LatencyMutex);
	LatencyTracker.RecordPageMiss(FNTCVTPageKey{ ProducerId, VAddress, VLevel }, NowSeconds);
}

void FNTCVTSharedProducerRegistry::RecordPageReady(uint64 ProducerId, uint8 VLevel, uint64 VAddress)
{
	const double NowSeconds = FPlatformTime::Seconds();
	FScopeLock Lock(&LatencyMutex);
	LatencyTracker.RecordPageReady(FNTCVTPageKey{ ProducerId, VAddress, VLevel }, NowSeconds);
}

void FNTCVTSharedProducerRegistry::RecordPendingResponse()
{
	PendingResponsesTotal.IncrementExchange();
}

void FNTCVTSharedProducerRegistry::RecordSaturatedResponse()
{
	SaturatedResponsesTotal.IncrementExchange();
}

void FNTCVTSharedProducerRegistry::Release(const FNTCVTSharedProducerKey& Key)
{
	check(IsInRenderingThread());
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> EntryToDestroy;
	{
		FScopeLock Lock(&RegistryMutex);
		TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* Found = Entries.Find(Key);
		if (!Found)
		{
			return;
		}

		TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry = *Found;
		Entry->RefCount -= 1;
		if (Entry->RefCount <= 0)
		{
			LatentCache.RemoveProducer(Entry->ProducerId);
			EntriesById.Remove(Entry->ProducerId);
			Entries.Remove(Key);
			PublishAtomicStatsLocked();
			EntryToDestroy = MoveTemp(Entry);
		}
	}

	if (EntryToDestroy.IsValid())
	{
		DestroyEntryOnRenderThread(EntryToDestroy);
	}
}

void FNTCVTSharedProducerRegistry::ShutdownAll()
{
	auto CleanupFn = [this]()
	{
		TArray<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>> EntriesToDestroy;
		{
			FScopeLock Lock(&RegistryMutex);
			EntriesToDestroy.Reserve(Entries.Num());
			for (TPair<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>>& Pair : Entries)
			{
				EntriesToDestroy.Add(MoveTemp(Pair.Value));
			}
			Entries.Reset();
			EntriesById.Reset();
			LatentCache.Reset();
			PublishAtomicStatsLocked();
		}
		for (const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry : EntriesToDestroy)
		{
			DestroyEntryOnRenderThread(Entry);
		}
	};
	if (IsInRenderingThread() || !GIsThreadedRendering)
	{
		CleanupFn();
	}
	else
	{
		ENQUEUE_RENDER_COMMAND(NTCVTShutdownSharedProducers)([CleanupFn](FRHICommandListImmediate&)
		{
			CleanupFn();
		});
		FlushRenderingCommands();
	}
}

#if WITH_DEV_AUTOMATION_TESTS
TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> FNTCVTSharedProducerRegistry::FindEntryByHandleForTest(
	const FVirtualTextureProducerHandle& Handle) const
{
	FScopeLock Lock(&RegistryMutex);
	for (const TPair<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>>& Pair : Entries)
	{
		if (Pair.Value.IsValid() && Pair.Value->ProducerHandle == Handle)
		{
			return Pair.Value;
		}
	}
	return nullptr;
}
#endif

void FNTCVTSharedProducerRegistry::GetStats(FNTCVTRuntimeStats& OutStats) const
{
	// 存量账本与累计事件从原子快照读取，延迟分位通过独立 LatencyMutex 读取，避免与 RegistryMutex 嵌套。
	OutStats.ActiveProducers = AtomicActiveProducers.Load();
	OutStats.LatentCacheResidentBytes = AtomicLatentResidentBytes.Load();
	OutStats.LatentCacheBudgetBytes = static_cast<int64>(FNTCVTProducerModule::GetLatentCacheBudgetMB()) * 1024ll * 1024ll;
	OutStats.LatentCacheEntries = AtomicLatentEntryCount.Load();
	OutStats.LatentAllocatedVRAMBytes = AtomicLatentAllocatedVRAMBytes.Load();
	OutStats.WeightsAllocatedVRAMBytes = AtomicWeightsAllocatedVRAMBytes.Load();
	OutStats.CompressedPayloadRAMBytes = AtomicCompressedPayloadRAMBytes.Load();
	OutStats.PagesProducedTotal = PagesProducedTotal.Load();
	OutStats.LatentMipsLoadedTotal = LatentMipsLoadedTotal.Load();
	OutStats.LatentMipsEvictedTotal = LatentMipsEvictedTotal.Load();
	OutStats.PendingResponsesTotal = PendingResponsesTotal.Load();
	OutStats.SaturatedResponsesTotal = SaturatedResponsesTotal.Load();

	FNTCVTLatencySummary LatencySummary;
	{
		FScopeLock Lock(&LatencyMutex);
		LatencySummary = LatencyTracker.ComputeSummary();
	}
	OutStats.LatencySampleCount = LatencySummary.SampleCount;
	OutStats.PageLatencyP50Ms = LatencySummary.P50Ms;
	OutStats.PageLatencyP95Ms = LatencySummary.P95Ms;
	OutStats.PageLatencyP99Ms = LatencySummary.P99Ms;
	OutStats.PageLatencyMaxMs = LatencySummary.MaxMs;
}

void FNTCVTSharedProducerRegistry::ResetStats()
{
	PagesProducedTotal.Store(0);
	LatentMipsLoadedTotal.Store(0);
	LatentMipsEvictedTotal.Store(0);
	PendingResponsesTotal.Store(0);
	SaturatedResponsesTotal.Store(0);
	{
		FScopeLock Lock(&LatencyMutex);
		LatencyTracker.Reset();
	}
}

void FNTCVTSharedProducerRegistry::DestroyEntryOnRenderThread(
	const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry)
{
	check(IsInRenderingThread());
	if (!Entry.IsValid())
	{
		return;
	}
	Entry->ProducerPtr = nullptr;
	if (Entry->ProducerHandle.IsValid() && FModuleManager::Get().IsModuleLoaded(TEXT("Renderer")))
	{
		GetRendererModule().ReleaseVirtualTextureProducer(Entry->ProducerHandle);
		Entry->ProducerHandle = FVirtualTextureProducerHandle();
	}
	Entry->LatentSRV.SafeRelease();
	Entry->LatentTextureRHI.SafeRelease();
	Entry->WeightsSRV.SafeRelease();
	Entry->WeightsBufferRHI.SafeRelease();
	Entry->CompressedPayload.Reset();
}

void FNTCVTSharedProducerRegistry::ApplyEvictionsOnRenderThread(const TArray<FNTCVTLatentCacheKey>& Evicted)
{
	check(IsInRenderingThread());
	if (Evicted.IsEmpty())
	{
		return;
	}
	TArray<TPair<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>, int32>> Victims;
	Victims.Reserve(Evicted.Num());
	{
		FScopeLock Lock(&RegistryMutex);
		for (const FNTCVTLatentCacheKey& Key : Evicted)
		{
			if (TWeakPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>* WeakPtr = EntriesById.Find(Key.ProducerId))
			{
				if (TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Victim = WeakPtr->Pin())
				{
					Victims.Emplace(MoveTemp(Victim), Key.NeuralMip);
				}
			}
		}
	}

	for (const TPair<TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>, int32>& Pair : Victims)
	{
		if (Pair.Key->ProducerPtr)
		{
			Pair.Key->ProducerPtr->OnNeuralMipEvicted(Pair.Value);
		}
	}
	LatentMipsEvictedTotal.AddExchange(static_cast<uint64>(Evicted.Num()));
}

void FNTCVTSharedProducerRegistry::SyncBudgetAndRegisterMips(
	const TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>& Entry,
	int32 StartMip,
	int32 EndMip,
	bool bPinned)
{
	check(IsInRenderingThread());
	const int64 BudgetBytes = static_cast<int64>(FNTCVTProducerModule::GetLatentCacheBudgetMB()) * 1024ll * 1024ll;
	TArray<FNTCVTLatentCacheKey> Evicted;
	{
		FScopeLock Lock(&RegistryMutex);
		if (LatentCache.GetBudgetBytes() != BudgetBytes)
		{
			LatentCache.SetBudgetBytes(BudgetBytes, Evicted);
		}
		for (int32 Mip = StartMip; Mip <= EndMip; ++Mip)
		{
			const int64 MipBytes = ComputeLatentMipBytes(Entry->LatentWidth, Entry->LatentHeight, Entry->LatentArraySize, Mip);
			LatentCache.InsertOrUpdate(
				FNTCVTLatentCacheKey{ Entry->ProducerId, Mip },
				MipBytes,
				GFrameNumberRenderThread,
				bPinned,
				Evicted);
		}
		PublishAtomicStatsLocked();
	}
	ApplyEvictionsOnRenderThread(Evicted);
}

void FNTCVTSharedProducerRegistry::PublishAtomicStatsLocked()
{
	int64 TotalLatentVRAM = 0;
	int64 TotalWeightsVRAM = 0;
	int64 TotalPayloadRAM = 0;
	for (const TPair<FNTCVTSharedProducerKey, TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe>>& Pair : Entries)
	{
		if (Pair.Value.IsValid())
		{
			TotalLatentVRAM += Pair.Value->LatentAllocatedBytes;
			TotalWeightsVRAM += Pair.Value->WeightsAllocatedBytes;
			TotalPayloadRAM += Pair.Value->CompressedPayloadBytes;
		}
	}
	AtomicActiveProducers.Store(Entries.Num());
	AtomicLatentResidentBytes.Store(LatentCache.GetResidentBytes());
	AtomicLatentEntryCount.Store(LatentCache.GetEntryCount());
	AtomicLatentAllocatedVRAMBytes.Store(TotalLatentVRAM);
	AtomicWeightsAllocatedVRAMBytes.Store(TotalWeightsVRAM);
	AtomicCompressedPayloadRAMBytes.Store(TotalPayloadRAM);
}

void NTCVTShutdownSharedProducers()
{
	FNTCVTSharedProducerRegistry::Get().ShutdownAll();
}

void NTCVTGetSharedProducerStats(FNTCVTRuntimeStats& OutStats)
{
	FNTCVTSharedProducerRegistry::Get().GetStats(OutStats);
}

void NTCVTResetSharedProducerStats()
{
	FNTCVTSharedProducerRegistry::Get().ResetStats();
}

#if WITH_DEV_AUTOMATION_TESTS
EVTRequestPageStatus NTCVTTest_RequestPageOnWorkerThread(
	const FVirtualTextureProducerHandle& Handle,
	uint8 LayerMask,
	uint8 VLevel,
	uint64 VAddress)
{
	TSharedPtr<FNTCVTSharedProducerEntry, ESPMode::ThreadSafe> Entry =
		FNTCVTSharedProducerRegistry::Get().FindEntryByHandleForTest(Handle);
	if (!Entry.IsValid() || !Entry->ProducerPtr)
	{
		return EVTRequestPageStatus::Invalid;
	}
	FNTCVirtualTextureProducer* Producer = Entry->ProducerPtr;
	FRHICommandListBase* CmdListPtr = nullptr;
	ENQUEUE_RENDER_COMMAND(NTCVTTestGrabCmdList)([&CmdListPtr](FRHICommandListImmediate& RHICmdList)
	{
		CmdListPtr = &RHICmdList;
	});
	FlushRenderingCommands();

	TFuture<EVTRequestPageStatus> Future = Async(EAsyncExecution::ThreadPool, [Producer, CmdListPtr, Handle, LayerMask, VLevel, VAddress]()
	{
		// 模拟 UE 5.8 FVirtualTextureSystem::BeginUpdate 在后台工作线程调用 RequestPageData（IsInRenderingThread()==false）。
		check(!IsInRenderingThread());
		return Producer->RequestPageData(*CmdListPtr, Handle, LayerMask, VLevel, VAddress, EVTRequestPagePriority::Normal).Status;
	});
	return Future.Get();
}
#endif
