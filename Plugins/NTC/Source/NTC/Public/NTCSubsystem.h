#pragma once

#include "CoreMinimal.h"
#include "Subsystems/EngineSubsystem.h"
#include "NTCSubsystem.generated.h"

/** On-Load 运行时解码耗时与计数统计（用于 HUD 与切关压测观测）。 */
USTRUCT(BlueprintType)
struct FNTCRuntimeStats
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	int32 DecodedSetCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	int32 DecodedTextureCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	float TotalDecodeMs = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	float TotalUploadMs = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	float LastDecodeMs = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	float LastUploadMs = 0.f;
};

/** 库和 D3D12 设备是否可用。初始化失败只记在这里，编辑器继续开。 */
UCLASS()
class NTC_API UNTCSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool IsAvailable() const;

	/** bit0 = OnLoad。v1 不会置上 OnSample。 */
	UFUNCTION(BlueprintCallable, Category = "NTC")
	int32 GetSupportedModes() const;

	/** 主动预热 LibNTC 与独立 D3D12 设备，返回预热耗时（ms），用于对比冷/热启动。 */
	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool WarmupDevice(float& OutWarmupMs);

	UFUNCTION(BlueprintCallable, Category = "NTC")
	FNTCRuntimeStats GetRuntimeStats() const;

	UFUNCTION(BlueprintCallable, Category = "NTC")
	void ResetRuntimeStats();

	/** 内部回调：UNTCTextureSet::EnsureDecoded 解码成功后累计统计。 */
	static void RecordDecodeTiming(int32 TextureCount, float DecodeMs, float UploadMs);

	/** 查询 libntc.dll 是否已加载（供 NTCVTProducer 模块能力探测，避免耦合私有头）。 */
	static bool IsLibraryLoaded();
};
