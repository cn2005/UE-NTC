// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTProducerModule.h"

#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ShaderCore.h"

DEFINE_LOG_CATEGORY(LogNTCVT);

// 在 NTCVTSharedProducerRegistry.cpp 中实现，避免头文件暴露渲染线程注册表细节。
void NTCVTShutdownSharedProducers();
void NTCVTGetSharedProducerStats(FNTCVTRuntimeStats& OutStats);
void NTCVTResetSharedProducerStats();

namespace
{
TAutoConsoleVariable<int32> CVarNTCVTEnable(
	TEXT("r.NTC.VT.Enable"),
	1,
	TEXT("Enable NTC Plan A Virtual Texture Page Producer (0=Disabled, 1=Enabled)."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarNTCVTMaxPagesPerFrame(
	TEXT("r.NTC.VT.MaxPagesPerFrame"),
	32,
	TEXT("Maximum NTC virtual texture page requests produced per frame before returning Saturated."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarNTCVTLatentCacheMB(
	TEXT("r.NTC.VT.LatentCacheMB"),
	256,
	TEXT("GPU memory budget (MB) for resident NTC Latent grids in Plan A VT Producer."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarNTCVTUseBlockCompression(
	TEXT("r.NTC.VT.UseBlockCompression"),
	1,
	TEXT("Use GPU BC7/BC5/BC4 block compression for VT physical pool (1=BCn, 0=Uncompressed BGRA8 baseline)."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarNTCVTLazyLatentStreaming(
	TEXT("r.NTC.VT.LazyLatentStreaming"),
	1,
	TEXT("Stream fine Latent neural mips asynchronously on demand under r.NTC.VT.LatentCacheMB LRU budget (1=Lazy, 0=All resident)."),
	ECVF_Default);

FAutoConsoleCommand CmdDumpNTCVTStats(
	TEXT("NTC.VT.DumpStats"),
	TEXT("Log current NTC Plan A VT Producer runtime statistics."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		const FNTCVTRuntimeStats Stats = FNTCVTProducerModule::GetRuntimeStats();
		constexpr double kInvMB = 1.0 / (1024.0 * 1024.0);
		UE_LOG(LogNTCVT, Display,
			TEXT("NTC.VT.Stats ActiveProducers=%d LatentLRU=%.2f/%.2f MB (%d entries) LatentVRAM=%.2f MB WeightsVRAM=%.2f MB PayloadRAM=%.2f MB PagesProduced=%llu LatentMipsLoaded=%llu Evicted=%llu Pending=%llu Saturated=%llu LatencyMs(n=%d P50=%.2f P95=%.2f P99=%.2f Max=%.2f)"),
			Stats.ActiveProducers,
			static_cast<double>(Stats.LatentCacheResidentBytes) * kInvMB,
			static_cast<double>(Stats.LatentCacheBudgetBytes) * kInvMB,
			Stats.LatentCacheEntries,
			static_cast<double>(Stats.LatentAllocatedVRAMBytes) * kInvMB,
			static_cast<double>(Stats.WeightsAllocatedVRAMBytes) * kInvMB,
			static_cast<double>(Stats.CompressedPayloadRAMBytes) * kInvMB,
			Stats.PagesProducedTotal,
			Stats.LatentMipsLoadedTotal,
			Stats.LatentMipsEvictedTotal,
			Stats.PendingResponsesTotal,
			Stats.SaturatedResponsesTotal,
			Stats.LatencySampleCount,
			Stats.PageLatencyP50Ms,
			Stats.PageLatencyP95Ms,
			Stats.PageLatencyP99Ms,
			Stats.PageLatencyMaxMs);
	}));

FAutoConsoleCommand CmdResetNTCVTStats(
	TEXT("NTC.VT.ResetStats"),
	TEXT("Reset NTC Plan A VT Producer latency window and event counters (keeps active VRAM/RAM gauges)."),
	FConsoleCommandDelegate::CreateLambda([]()
	{
		FNTCVTProducerModule::ResetRuntimeStats();
		UE_LOG(LogNTCVT, Display, TEXT("NTC.VT.ResetStats done."));
	}));
} // namespace

void FNTCVTProducerModule::StartupModule()
{
	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("NTC")))
	{
		const FString PluginShadersDir = FPaths::Combine(Plugin->GetBaseDir(), TEXT("Shaders"));
		if (FPaths::DirectoryExists(PluginShadersDir))
		{
			AddShaderSourceDirectoryMapping(TEXT("/Plugin/NTCVT"), PluginShadersDir);
		}
	}

	UE_LOG(LogNTCVT, Display,
		TEXT("NTCVTProducer module started (Enable=%d, MaxPagesPerFrame=%d, LatentCacheMB=%d, UseBCn=%d, LazyLatent=%d)."),
		IsVTProducerEnabled() ? 1 : 0,
		GetMaxPagesPerFrame(),
		GetLatentCacheBudgetMB(),
		UseBlockCompression() ? 1 : 0,
		UseLazyLatentStreaming() ? 1 : 0);
}

void FNTCVTProducerModule::ShutdownModule()
{
	NTCVTShutdownSharedProducers();
}

bool FNTCVTProducerModule::IsVTProducerEnabled()
{
	return CVarNTCVTEnable.GetValueOnAnyThread() != 0;
}

int32 FNTCVTProducerModule::GetMaxPagesPerFrame()
{
	return FMath::Max(1, CVarNTCVTMaxPagesPerFrame.GetValueOnAnyThread());
}

int32 FNTCVTProducerModule::GetLatentCacheBudgetMB()
{
	return FMath::Max(1, CVarNTCVTLatentCacheMB.GetValueOnAnyThread());
}

bool FNTCVTProducerModule::UseBlockCompression()
{
	return CVarNTCVTUseBlockCompression.GetValueOnAnyThread() != 0;
}

bool FNTCVTProducerModule::UseLazyLatentStreaming()
{
	return CVarNTCVTLazyLatentStreaming.GetValueOnAnyThread() != 0;
}

FNTCVTRuntimeStats FNTCVTProducerModule::GetRuntimeStats()
{
	FNTCVTRuntimeStats Stats;
	NTCVTGetSharedProducerStats(Stats);
	return Stats;
}

void FNTCVTProducerModule::ResetRuntimeStats()
{
	NTCVTResetSharedProducerStats();
}

IMPLEMENT_MODULE(FNTCVTProducerModule, NTCVTProducer)
