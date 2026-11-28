// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTProducerModule.h"

#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "ShaderCore.h"

DEFINE_LOG_CATEGORY(LogNTCVT);

namespace
{
TAutoConsoleVariable<int32> CVarNTCVTEnable(
	TEXT("r.NTC.VT.Enable"),
	1,
	TEXT("Enable NTC Plan A Virtual Texture Page Producer (0=Disabled, 1=Enabled)."),
	ECVF_Default);

TAutoConsoleVariable<int32> CVarNTCVTMaxPagesPerFrame(
	TEXT("r.NTC.VT.MaxPagesPerFrame"),
	8,
	TEXT("Maximum NTC virtual texture pages produced per frame before returning Saturated."),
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
}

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

	UE_LOG(LogNTCVT, Display, TEXT("NTCVTProducer module started (r.NTC.VT.Enable=%d, MaxPagesPerFrame=%d)."),
		GetMaxPagesPerFrame() > 0 && IsVTProducerEnabled() ? 1 : 0,
		GetMaxPagesPerFrame());
}

void FNTCVTProducerModule::ShutdownModule()
{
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
	return FMath::Max(16, CVarNTCVTLatentCacheMB.GetValueOnAnyThread());
}

bool FNTCVTProducerModule::UseBlockCompression()
{
	return CVarNTCVTUseBlockCompression.GetValueOnAnyThread() != 0;
}

IMPLEMENT_MODULE(FNTCVTProducerModule, NTCVTProducer)
