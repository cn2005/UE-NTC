// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "Modules/ModuleInterface.h"

DECLARE_LOG_CATEGORY_EXTERN(LogNTCVT, Log, All);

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
};
