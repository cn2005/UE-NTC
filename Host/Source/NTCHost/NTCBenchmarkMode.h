// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/HUD.h"
#include "GameFramework/PlayerController.h"
#include "NTCBenchmarkMode.generated.h"

/**
 * 切关压测 HUD：无 UMG 依赖，PIE 与 Shipping 通用。
 * 显示当前关卡、NTC 解码套数/耗时（decode_ms / upload_ms）与进程物理内存。
 */
UCLASS()
class NTCHOST_API ANTCBenchmarkHUD : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;
	void ShowToast(const FString& Message, float DurationSeconds = 4.f);

private:
	FString ToastMessage;
	double ToastExpireTime = 0.0;
};

/**
 * 切关压测控制器：支持键盘 1/2/3 切关、G 手动触发 GC、W 预热 DX12 设备。
 * 关卡列表可通过 DefaultGame.ini 配置，无需重新编译。
 */
UCLASS(Config = Game)
class NTCHOST_API ANTCBenchmarkPlayerController : public APlayerController
{
	GENERATED_BODY()

public:
	ANTCBenchmarkPlayerController();

	UPROPERTY(Config, EditAnywhere, BlueprintReadWrite, Category = "NTC|Benchmark")
	TArray<FString> BenchmarkLevels;

	UFUNCTION(BlueprintCallable, Category = "NTC|Benchmark")
	void SwitchToLevelIndex(int32 Index);

	UFUNCTION(BlueprintCallable, Category = "NTC|Benchmark")
	void TriggerGarbageCollection();

	UFUNCTION(BlueprintCallable, Category = "NTC|Benchmark")
	void TriggerWarmupDevice();

protected:
	virtual void SetupInputComponent() override;

private:
	void OnKey1() { SwitchToLevelIndex(0); }
	void OnKey2() { SwitchToLevelIndex(1); }
	void OnKey3() { SwitchToLevelIndex(2); }
};

UCLASS()
class NTCHOST_API ANTCBenchmarkGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ANTCBenchmarkGameMode();
};
