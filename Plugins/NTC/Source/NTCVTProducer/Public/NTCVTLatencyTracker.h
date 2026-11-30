// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"

struct NTCVTPRODUCER_API FNTCVTPageKey
{
	uint64 ProducerId = 0;
	uint64 VAddress = 0;
	uint8 VLevel = 0;

	bool operator==(const FNTCVTPageKey& Other) const
	{
		return ProducerId == Other.ProducerId
			&& VAddress == Other.VAddress
			&& VLevel == Other.VLevel;
	}

	friend uint32 GetTypeHash(const FNTCVTPageKey& Key)
	{
		uint32 Hash = ::GetTypeHash(Key.ProducerId);
		Hash = HashCombine(Hash, ::GetTypeHash(Key.VAddress));
		Hash = HashCombine(Hash, ::GetTypeHash(Key.VLevel));
		return Hash;
	}
};

struct NTCVTPRODUCER_API FNTCVTLatencySummary
{
	int32 SampleCount = 0;
	double P50Ms = 0.0;
	double P95Ms = 0.0;
	double P99Ms = 0.0;
	double MaxMs = 0.0;
};

/**
 * 方案 A Page Miss → Ready 延迟滑动窗口追踪器（纯数据 Seam，零 RHI 依赖）：
 * - 同一虚拟页在 Pending/Saturated 重试期间保留首次缺页时间戳，避免掩盖真实排队等待；
 * - 使用固定容量环形样本窗口计算 P50 / P95 / P99 / Max；
 * - 对未完成的 Pending 表施加上限淘汰，防止相机高速飞离导致永不回来的挂起页泄漏内存。
 */
class NTCVTPRODUCER_API FNTCVTLatencyTracker
{
public:
	explicit FNTCVTLatencyTracker(int32 InWindowCapacity = 2048, int32 InMaxPendingEntries = 4096);

	/** 记录某页首次缺页时刻（若该页已在 Pending 表中则忽略，保留首次时刻）。 */
	void RecordPageMiss(const FNTCVTPageKey& Key, double NowSeconds);

	/** 记录某页提交 Finalize 时刻并产出一条延迟样本；若无对应 Miss 记录（如刚 Reset）则返回 false。 */
	bool RecordPageReady(const FNTCVTPageKey& Key, double NowSeconds);

	/** 计算当前环形样本窗口的 P50 / P95 / P99 / Max 分位数摘要。 */
	FNTCVTLatencySummary ComputeSummary() const;

	/** 清空样本窗口与挂起页表（供 NTC.VT.ResetStats 剔除冷启动暖机帧）。 */
	void Reset();

	int32 GetPendingCount() const { return PendingStartSeconds.Num(); }
	int32 GetSampleCount() const { return Samples.Num(); }

private:
	int32 WindowCapacity = 2048;
	int32 MaxPendingEntries = 4096;
	int32 WriteCursor = 0;
	TMap<FNTCVTPageKey, double> PendingStartSeconds;
	TArray<double> Samples;
};
