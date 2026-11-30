// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Engine/GameInstance.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/HUD.h"
#include "GameFramework/PlayerController.h"
#include "NTCBenchmarkMode.generated.h"

struct IDXGIAdapter3;

UENUM(BlueprintType)
enum class ENTCBenchmarkPhase : uint8
{
	Idle,
	LoadingMap,
	Settling
};

/** 单次切关或手动采样记录的端到端加载时间与瞬时硬件峰值。 */
USTRUCT(BlueprintType)
struct FNTCBenchmarkRecord
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	FString Timestamp;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	FString Tag;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	FString TargetLevel;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	bool bWarmedUp = false;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	float WarmupMs = 0.f;

	/** OpenLevel -> PostLoadMapWithWorld */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double MapLoadMs = 0.0;

	/** OpenLevel -> 首帧完成（含 NTC BeginPlay 解码） */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double FirstFrameTotalMs = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double MaxFrameTimeMs = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int32 DecodedSetCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int32 DecodedTextureCount = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	float TotalDecodeMs = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	float TotalUploadMs = 0.f;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double BaselineRamMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double PeakRamMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double SteadyRamMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double BaselineVramMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double PeakVramMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double SteadyVramMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VramBudgetMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int32 VTActiveProducers = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatentLruMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatentVramMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTWeightsVramMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTPayloadRamMB = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int64 VTPagesProduced = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int64 VTPendingResponses = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int64 VTSaturatedResponses = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	int32 VTLatencySamples = 0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatencyP50Ms = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatencyP95Ms = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatencyP99Ms = 0.0;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC|Benchmark")
	double VTLatencyMaxMs = 0.0;
};

/**
 * 跨关存活的压测实例：负责 OpenLevel 端到端计时、切关窗口内 RAM / DXGI Local VRAM 瞬时峰值采样与 CSV 自动落盘。
 */
UCLASS()
class NTCHOST_API UNTCBenchmarkGameInstance : public UGameInstance
{
	GENERATED_BODY()

public:
	virtual void Init() override;
	virtual void Shutdown() override;

	/** 开始一次带计时的切关采样（切关前重置 NTC 统计并记录基线 RAM/VRAM）。 */
	void BeginLevelSwitch(const FString& InTag, const FString& InLevelPath);

	/** 触发并记录 DX12 预暖状态。 */
	bool TriggerWarmup(float& OutWarmupMs);

	/** 手动采样当前瞬时 RAM/VRAM 并追加写入 CSV。 */
	FString RecordManualSnapshot(const FString& InTag);

	/** 实时采样当前进程物理内存与 DXGI 本地显存（MB）。 */
	void SampleCurrentHardware(double& OutRamMB, double& OutVramMB, double& OutVramBudgetMB) const;

	ENTCBenchmarkPhase GetPhase() const { return Phase; }
	bool IsDeviceWarmedUp() const { return bDeviceWarmedUp; }
	float GetWarmupMs() const { return LastWarmupMs; }
	const FNTCBenchmarkRecord& GetCurrentOrLastRecord() const { return ActiveRecord; }
	const FString& GetLastCsvPath() const { return LastCsvPath; }

private:
	void InitDxgiAdapter();
	void ReleaseDxgiAdapter();
	void HandlePostLoadMap(UWorld* LoadedWorld);
	bool HandleTick(float DeltaTime);
	void SampleIntoActiveRecord(float DeltaTimeSec);
	void FinalizeAndWriteCsv();
	bool AppendRecordToCsv(const FNTCBenchmarkRecord& Record, FString& OutPath);

	IDXGIAdapter3* DxgiAdapter = nullptr;
	FDelegateHandle PostLoadMapHandle;
	FTSTicker::FDelegateHandle TickerHandle;

	ENTCBenchmarkPhase Phase = ENTCBenchmarkPhase::Idle;
	bool bDeviceWarmedUp = false;
	float LastWarmupMs = 0.f;

	double SwitchStartTimeSec = 0.0;
	double MapLoadedTimeSec = 0.0;
	int32 FramesSinceMapLoad = 0;

	FNTCBenchmarkRecord ActiveRecord;
	FString LastCsvPath;
};

/**
 * 切关压测 HUD：无 UMG 依赖，PIE 与 Shipping 通用。
 * 显示当前关卡、预暖状态、端到端加载耗时、NTC 解码耗时、以及 RAM / DXGI VRAM 瞬时与窗口峰值。
 */
UCLASS()
class NTCHOST_API ANTCBenchmarkHUD : public AHUD
{
	GENERATED_BODY()

public:
	virtual void DrawHUD() override;
	void ShowToast(const FString& Message, float DurationSeconds = 5.f);

private:
	FString ToastMessage;
	double ToastExpireTime = 0.0;
};

/**
 * 切关压测控制器：
 * [1] Compare_NTC | [2] Compare_Standard | [3..5] 可在 DefaultGame.ini 追加自定义槽位
 * [W] 预暖 DX12 | [G] 强制 GC | [R] 手动记录稳态 CSV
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

	UFUNCTION(BlueprintCallable, Category = "NTC|Benchmark")
	void RecordSnapshotNow();

protected:
	virtual void SetupInputComponent() override;

private:
	void OnKey1() { SwitchToLevelIndex(0); }
	void OnKey2() { SwitchToLevelIndex(1); }
	void OnKey3() { SwitchToLevelIndex(2); }
	void OnKey4() { SwitchToLevelIndex(3); }
};

UCLASS()
class NTCHOST_API ANTCBenchmarkGameMode : public AGameModeBase
{
	GENERATED_BODY()

public:
	ANTCBenchmarkGameMode();
};
