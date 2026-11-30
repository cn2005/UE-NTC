// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

DECLARE_LOG_CATEGORY_EXTERN(LogNTCVT, Log, All);

/** 方案 A 运行期观测统计（供 NTC.VT.DumpStats 与自动化压测读取）。 */
struct NTCVTPRODUCER_API FNTCVTRuntimeStats
{
	int32 ActiveProducers = 0;
	/** LRU 逻辑驻留的 Latent Mip 字节总和（不含已被逻辑淘汰的 Mip）。 */
	int64 LatentCacheResidentBytes = 0;
	int64 LatentCacheBudgetBytes = 0;
	int32 LatentCacheEntries = 0;
	/** GPU 实际分配的 Latent Texture2DArray 全 Mip 链 VRAM 字节总和。 */
	int64 LatentAllocatedVRAMBytes = 0;
	/** GPU 实际分配的 INT8 MLP Weights ByteAddressBuffer VRAM 字节总和。 */
	int64 WeightsAllocatedVRAMBytes = 0;
	/** 懒加载模式下 CPU RAM 常驻的压缩态 .ntc 载荷字节总和。 */
	int64 CompressedPayloadRAMBytes = 0;
	uint64 PagesProducedTotal = 0;
	uint64 LatentMipsLoadedTotal = 0;
	uint64 LatentMipsEvictedTotal = 0;
	uint64 PendingResponsesTotal = 0;
	uint64 SaturatedResponsesTotal = 0;
	int32 LatencySampleCount = 0;
	double PageLatencyP50Ms = 0.0;
	double PageLatencyP95Ms = 0.0;
	double PageLatencyP99Ms = 0.0;
	double PageLatencyMaxMs = 0.0;
};

class NTCVTPRODUCER_API FNTCVTProducerModule : public IModuleInterface
{
public:
	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

	/** 读取运行时总开关 r.NTC.VT.Enable。 */
	static bool IsVTProducerEnabled();

	/** 读取每帧最大缺页生产上限 r.NTC.VT.MaxPagesPerFrame。 */
	static int32 GetMaxPagesPerFrame();

	/** 读取 Latent 缓存预算上限（MB）r.NTC.VT.LatentCacheMB。 */
	static int32 GetLatentCacheBudgetMB();

	/** 读取是否启用 GPU BCn 块压缩入池 r.NTC.VT.UseBlockCompression（1=BC7/BC5/BC4，0=未压缩 BGRA8 基准）。 */
	static bool UseBlockCompression();

	/** 读取是否启用细 Latent Mip 按需异步流送与 LRU 预算 r.NTC.VT.LazyLatentStreaming（1=按需，0=全常驻对照）。 */
	static bool UseLazyLatentStreaming();

	/** 读取当前运行期统计快照。 */
	static FNTCVTRuntimeStats GetRuntimeStats();

	/** 重置延迟窗口与累计事件计数器（保留当前活跃 Producer 的显存/内存存量账本）。 */
	static void ResetRuntimeStats();
};
