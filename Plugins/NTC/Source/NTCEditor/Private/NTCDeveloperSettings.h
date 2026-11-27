#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "NTCDeveloperSettings.generated.h"

/**
 * NTC Editor 插件设置（Project Settings → Plugins → NTC）。
 * 包含 Cook 源贴图剥离开关与「非 VT + 盈亏平衡」预检门控阈值。
 */
UCLASS(config = Game, defaultconfig, meta = (DisplayName = "NTC"))
class NTCEDITOR_API UNTCDeveloperSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	/** Cook 时是否将已被引用的 NTC 源贴图标为 NeverCook。默认关闭，避免未检查引用关系就剥离贴图。 */
	UPROPERTY(config, EditAnywhere, Category = "Cook")
	bool bStripSourceTexturesWhenCooking = false;

	/** 批量绑定文件夹前是否强制执行「非 VT 占比 + 净省包体」盈亏平衡门控。 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate")
	bool bEnablePreflightGate = true;

	/**
	 * 目标文件夹内非 VT 贴图像素面积占总贴图像素面积（VT + 非 VT）的最低比例。
	 * 低于该值说明场景以 Virtual Texture 为主，v1 On-Load 收益不足且会引入启动/显存尖峰，默认拦截。
	 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float MinNonVTPixelRatio = 0.50f;

	/**
	 * 扣除 libntc.dll 固定开销后，预计至少净省多少 MB 包体才允许启用 NTC On-Load。
	 * 过小的净节省不足以抵消独立 DX12 设备冷启动 PSO 编译（~3s）与瞬时内存尖峰。
	 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "0.0"))
	float MinNetSavingsMB = 20.0f;

	/** libntc.dll 带入打包产物的固定运行库开销（MB，v0.10.1-beta Win64 实测 6.67 MB）。 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "0.0"))
	float RuntimeOverheadMB = 6.67f;

	/** 单套贴图集允许接入的最少总通道数；单/双通道 BC4 图按 5 bpp 压 NTC 容易反膨胀。 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "1", ClampMax = "16"))
	int32 MinChannelsPerSet = 3;

	/** 单套贴图集主贴图最大边长的最小分辨率门槛（像素）。 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "64", ClampMax = "8192"))
	int32 MinTextureDimension = 512;

	/** 预检估算与新建 UNTCTextureSet 默认使用的目标码率（bits per pixel）。 */
	UPROPERTY(config, EditAnywhere, Category = "Compression", meta = (ClampMin = "0.5", ClampMax = "20.0"))
	float DefaultBitsPerPixel = 5.0f;

	/**
	 * 传统 BCn Mip 链经 pak 二次压缩（Oodle Kraken / Deflate）后的经验压缩系数。
	 * 基于实测（10.64 MB / 16.03 MB ≈ 0.66），用于在 Cook 前保守估算真实包体节省。
	 */
	UPROPERTY(config, EditAnywhere, Category = "Preflight Gate", meta = (ClampMin = "0.2", ClampMax = "1.0"))
	float EstimatedBcnPackagedRatio = 0.66f;

	virtual FName GetCategoryName() const override
	{
		return TEXT("Plugins");
	}
};
