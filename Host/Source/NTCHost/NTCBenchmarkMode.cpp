// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCBenchmarkMode.h"

#include "NTCSubsystem.h"
#include "NTCVTProducerModule.h"

#include "Components/InputComponent.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMemory.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UObject/UObjectGlobals.h"

#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#include <dxgi1_4.h>
#include "Windows/HideWindowsPlatformTypes.h"
#endif

DEFINE_LOG_CATEGORY_STATIC(LogNTCBenchmark, Log, All);

namespace
{

constexpr double BytesToMB = 1.0 / (1024.0 * 1024.0);
constexpr double SettleDurationSeconds = 2.0;

const TCHAR* SlotTagForIndex(const int32 Index)
{
	switch (Index)
	{
	case 0: return TEXT("Compare_NTC");
	case 1: return TEXT("Compare_Standard");
	default: return TEXT("Custom");
	}
}

const TCHAR* PhaseToString(const ENTCBenchmarkPhase Phase)
{
	switch (Phase)
	{
	case ENTCBenchmarkPhase::LoadingMap: return TEXT("LOADING");
	case ENTCBenchmarkPhase::Settling:   return TEXT("SETTLING");
	default:                             return TEXT("IDLE");
	}
}

void FillPlanAVTStats(FNTCBenchmarkRecord& Record)
{
	const FNTCVTRuntimeStats VTStats = FNTCVTProducerModule::GetRuntimeStats();
	Record.VTActiveProducers = VTStats.ActiveProducers;
	Record.VTLatentLruMB = static_cast<double>(VTStats.LatentCacheResidentBytes) * BytesToMB;
	Record.VTLatentVramMB = static_cast<double>(VTStats.LatentAllocatedVRAMBytes) * BytesToMB;
	Record.VTWeightsVramMB = static_cast<double>(VTStats.WeightsAllocatedVRAMBytes) * BytesToMB;
	Record.VTPayloadRamMB = static_cast<double>(VTStats.CompressedPayloadRAMBytes) * BytesToMB;
	Record.VTPagesProduced = static_cast<int64>(VTStats.PagesProducedTotal);
	Record.VTPendingResponses = static_cast<int64>(VTStats.PendingResponsesTotal);
	Record.VTSaturatedResponses = static_cast<int64>(VTStats.SaturatedResponsesTotal);
	Record.VTLatencySamples = VTStats.LatencySampleCount;
	Record.VTLatencyP50Ms = VTStats.PageLatencyP50Ms;
	Record.VTLatencyP95Ms = VTStats.PageLatencyP95Ms;
	Record.VTLatencyP99Ms = VTStats.PageLatencyP99Ms;
	Record.VTLatencyMaxMs = VTStats.PageLatencyMaxMs;
}

} // namespace

void UNTCBenchmarkGameInstance::Init()
{
	Super::Init();
	InitDxgiAdapter();
	PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &UNTCBenchmarkGameInstance::HandlePostLoadMap);
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UNTCBenchmarkGameInstance::HandleTick));
}

void UNTCBenchmarkGameInstance::Shutdown()
{
	if (PostLoadMapHandle.IsValid())
	{
		FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);
		PostLoadMapHandle.Reset();
	}
	if (TickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
		TickerHandle.Reset();
	}
	ReleaseDxgiAdapter();
	Super::Shutdown();
}

void UNTCBenchmarkGameInstance::InitDxgiAdapter()
{
#if PLATFORM_WINDOWS
	ReleaseDxgiAdapter();
	IDXGIFactory4* Factory = nullptr;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&Factory))) || !Factory)
	{
		UE_LOG(LogNTCBenchmark, Warning, TEXT("CreateDXGIFactory1 failed; VRAM metrics will be 0."));
		return;
	}

	IDXGIAdapter3* BestAdapter = nullptr;
	SIZE_T BestDedicatedBytes = 0;

	for (UINT AdapterIdx = 0; ; ++AdapterIdx)
	{
		IDXGIAdapter1* Candidate = nullptr;
		if (Factory->EnumAdapters1(AdapterIdx, &Candidate) == DXGI_ERROR_NOT_FOUND)
		{
			break;
		}
		if (!Candidate)
		{
			continue;
		}
		DXGI_ADAPTER_DESC1 Desc = {};
		if (SUCCEEDED(Candidate->GetDesc1(&Desc)))
		{
			const bool bIsSoftware = (Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
			if (!bIsSoftware && Desc.DedicatedVideoMemory >= BestDedicatedBytes)
			{
				IDXGIAdapter3* Adapter3 = nullptr;
				if (SUCCEEDED(Candidate->QueryInterface(IID_PPV_ARGS(&Adapter3))) && Adapter3)
				{
					if (BestAdapter)
					{
						BestAdapter->Release();
					}
					BestAdapter = Adapter3;
					BestDedicatedBytes = Desc.DedicatedVideoMemory;
				}
			}
		}
		Candidate->Release();
	}
	Factory->Release();
	DxgiAdapter = BestAdapter;
#endif
}

void UNTCBenchmarkGameInstance::ReleaseDxgiAdapter()
{
#if PLATFORM_WINDOWS
	if (DxgiAdapter)
	{
		DxgiAdapter->Release();
		DxgiAdapter = nullptr;
	}
#endif
}

void UNTCBenchmarkGameInstance::SampleCurrentHardware(double& OutRamMB, double& OutVramMB, double& OutVramBudgetMB) const
{
	const FPlatformMemoryStats MemStats = FPlatformMemory::GetStats();
	OutRamMB = static_cast<double>(MemStats.UsedPhysical) * BytesToMB;
	OutVramMB = 0.0;
	OutVramBudgetMB = 0.0;

#if PLATFORM_WINDOWS
	if (DxgiAdapter)
	{
		DXGI_QUERY_VIDEO_MEMORY_INFO Info = {};
		if (SUCCEEDED(DxgiAdapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &Info)))
		{
			OutVramMB = static_cast<double>(Info.CurrentUsage) * BytesToMB;
			OutVramBudgetMB = static_cast<double>(Info.Budget) * BytesToMB;
		}
	}
#endif
}

bool UNTCBenchmarkGameInstance::TriggerWarmup(float& OutWarmupMs)
{
	OutWarmupMs = 0.f;
	if (!GEngine)
	{
		return false;
	}
	UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>();
	if (!Sub)
	{
		return false;
	}
	const bool bOk = Sub->WarmupDevice(OutWarmupMs);
	if (bOk)
	{
		bDeviceWarmedUp = true;
		LastWarmupMs = OutWarmupMs;
	}
	return bOk;
}

void UNTCBenchmarkGameInstance::BeginLevelSwitch(const FString& InTag, const FString& InLevelPath)
{
	if (GEngine)
	{
		if (UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
		{
			Sub->ResetRuntimeStats();
		}
	}
	FNTCVTProducerModule::ResetRuntimeStats();

	double BaseRam = 0.0;
	double BaseVram = 0.0;
	double BudgetVram = 0.0;
	SampleCurrentHardware(BaseRam, BaseVram, BudgetVram);

	ActiveRecord = FNTCBenchmarkRecord();
	ActiveRecord.Timestamp = FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M:%S"));
	ActiveRecord.Tag = InTag;
	ActiveRecord.TargetLevel = InLevelPath;
	ActiveRecord.bWarmedUp = bDeviceWarmedUp;
	ActiveRecord.WarmupMs = LastWarmupMs;
	ActiveRecord.BaselineRamMB = BaseRam;
	ActiveRecord.PeakRamMB = BaseRam;
	ActiveRecord.SteadyRamMB = BaseRam;
	ActiveRecord.BaselineVramMB = BaseVram;
	ActiveRecord.PeakVramMB = BaseVram;
	ActiveRecord.SteadyVramMB = BaseVram;
	ActiveRecord.VramBudgetMB = BudgetVram;

	SwitchStartTimeSec = FPlatformTime::Seconds();
	MapLoadedTimeSec = 0.0;
	FramesSinceMapLoad = 0;
	Phase = ENTCBenchmarkPhase::LoadingMap;

	UE_LOG(LogNTCBenchmark, Display,
		TEXT("BeginLevelSwitch tag=%s level=%s warmed=%d base_ram=%.1fMB base_vram=%.1fMB"),
		*InTag, *InLevelPath, bDeviceWarmedUp ? 1 : 0, BaseRam, BaseVram);

	UGameplayStatics::OpenLevel(this, FName(*InLevelPath));
}

void UNTCBenchmarkGameInstance::HandlePostLoadMap(UWorld* LoadedWorld)
{
	if (Phase != ENTCBenchmarkPhase::LoadingMap)
	{
		return;
	}
	const double Now = FPlatformTime::Seconds();
	MapLoadedTimeSec = Now;
	ActiveRecord.MapLoadMs = (Now - SwitchStartTimeSec) * 1000.0;
	FramesSinceMapLoad = 0;
	Phase = ENTCBenchmarkPhase::Settling;

	SampleIntoActiveRecord(0.f);
	UE_LOG(LogNTCBenchmark, Display,
		TEXT("PostLoadMap tag=%s world=%s map_load_ms=%.2f peak_ram=%.1fMB peak_vram=%.1fMB"),
		*ActiveRecord.Tag, LoadedWorld ? *LoadedWorld->GetMapName() : TEXT("None"),
		ActiveRecord.MapLoadMs, ActiveRecord.PeakRamMB, ActiveRecord.PeakVramMB);
}

void UNTCBenchmarkGameInstance::SampleIntoActiveRecord(const float DeltaTimeSec)
{
	double CurRam = 0.0;
	double CurVram = 0.0;
	double BudgetVram = 0.0;
	SampleCurrentHardware(CurRam, CurVram, BudgetVram);

	ActiveRecord.PeakRamMB = FMath::Max(ActiveRecord.PeakRamMB, CurRam);
	ActiveRecord.PeakVramMB = FMath::Max(ActiveRecord.PeakVramMB, CurVram);
	ActiveRecord.SteadyRamMB = CurRam;
	ActiveRecord.SteadyVramMB = CurVram;
	if (BudgetVram > 0.0)
	{
		ActiveRecord.VramBudgetMB = BudgetVram;
	}
	const double FrameMs = static_cast<double>(DeltaTimeSec) * 1000.0;
	ActiveRecord.MaxFrameTimeMs = FMath::Max(ActiveRecord.MaxFrameTimeMs, FrameMs);

	if (GEngine)
	{
		if (const UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
		{
			const FNTCRuntimeStats Stats = Sub->GetRuntimeStats();
			ActiveRecord.DecodedSetCount = Stats.DecodedSetCount;
			ActiveRecord.DecodedTextureCount = Stats.DecodedTextureCount;
			ActiveRecord.TotalDecodeMs = Stats.TotalDecodeMs;
			ActiveRecord.TotalUploadMs = Stats.TotalUploadMs;
		}
	}
	FillPlanAVTStats(ActiveRecord);
}

bool UNTCBenchmarkGameInstance::HandleTick(const float DeltaTime)
{
	if (Phase == ENTCBenchmarkPhase::LoadingMap)
	{
		SampleIntoActiveRecord(DeltaTime);
	}
	else if (Phase == ENTCBenchmarkPhase::Settling)
	{
		++FramesSinceMapLoad;
		SampleIntoActiveRecord(DeltaTime);

		const double Now = FPlatformTime::Seconds();
		if (FramesSinceMapLoad == 1)
		{
			ActiveRecord.FirstFrameTotalMs = (Now - SwitchStartTimeSec) * 1000.0;
		}
		if ((Now - MapLoadedTimeSec) >= SettleDurationSeconds && FramesSinceMapLoad >= 5)
		{
			FinalizeAndWriteCsv();
		}
	}
	return true;
}

void UNTCBenchmarkGameInstance::FinalizeAndWriteCsv()
{
	Phase = ENTCBenchmarkPhase::Idle;
	FString CsvPath;
	const bool bSaved = AppendRecordToCsv(ActiveRecord, CsvPath);
	LastCsvPath = CsvPath;

	UE_LOG(LogNTCBenchmark, Display,
		TEXT("BenchmarkDone tag=%s map_ms=%.2f first_frame_ms=%.2f decode_ms=%.2f upload_ms=%.2f sets=%d tex=%d ram=%.1f/%.1f/%.1fMB vram=%.1f/%.1f/%.1fMB csv=%s"),
		*ActiveRecord.Tag, ActiveRecord.MapLoadMs, ActiveRecord.FirstFrameTotalMs,
		ActiveRecord.TotalDecodeMs, ActiveRecord.TotalUploadMs,
		ActiveRecord.DecodedSetCount, ActiveRecord.DecodedTextureCount,
		ActiveRecord.BaselineRamMB, ActiveRecord.PeakRamMB, ActiveRecord.SteadyRamMB,
		ActiveRecord.BaselineVramMB, ActiveRecord.PeakVramMB, ActiveRecord.SteadyVramMB,
		bSaved ? *CsvPath : TEXT("FAILED"));

	if (UWorld* World = GetWorld())
	{
		if (APlayerController* PC = World->GetFirstPlayerController())
		{
			if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(PC->GetHUD()))
			{
				BenchHUD->ShowToast(FString::Printf(
					TEXT("Saved [%s] Total=%.1fms PeakRAM=%.0fMB PeakVRAM=%.0fMB -> CSV"),
					*ActiveRecord.Tag, ActiveRecord.FirstFrameTotalMs, ActiveRecord.PeakRamMB, ActiveRecord.PeakVramMB), 6.f);
			}
		}
	}
}

FString UNTCBenchmarkGameInstance::RecordManualSnapshot(const FString& InTag)
{
	FNTCBenchmarkRecord Snap;
	Snap.Timestamp = FDateTime::Now().ToString(TEXT("%Y-%m-%d %H:%M:%S"));
	Snap.Tag = InTag;
	Snap.TargetLevel = GetWorld() ? GetWorld()->GetMapName() : TEXT("None");
	Snap.bWarmedUp = bDeviceWarmedUp;
	Snap.WarmupMs = LastWarmupMs;

	double CurRam = 0.0;
	double CurVram = 0.0;
	double BudgetVram = 0.0;
	SampleCurrentHardware(CurRam, CurVram, BudgetVram);
	Snap.BaselineRamMB = Snap.PeakRamMB = Snap.SteadyRamMB = CurRam;
	Snap.BaselineVramMB = Snap.PeakVramMB = Snap.SteadyVramMB = CurVram;
	Snap.VramBudgetMB = BudgetVram;

	if (GEngine)
	{
		if (const UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
		{
			const FNTCRuntimeStats Stats = Sub->GetRuntimeStats();
			Snap.DecodedSetCount = Stats.DecodedSetCount;
			Snap.DecodedTextureCount = Stats.DecodedTextureCount;
			Snap.TotalDecodeMs = Stats.TotalDecodeMs;
			Snap.TotalUploadMs = Stats.TotalUploadMs;
		}
	}
	FillPlanAVTStats(Snap);

	FString CsvPath;
	AppendRecordToCsv(Snap, CsvPath);
	LastCsvPath = CsvPath;
	return CsvPath;
}

bool UNTCBenchmarkGameInstance::AppendRecordToCsv(const FNTCBenchmarkRecord& R, FString& OutPath)
{
	const FString Dir = FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("NTCBenchmark"));
	IFileManager::Get().MakeDirectory(*Dir, true);
	OutPath = FPaths::Combine(Dir, TEXT("benchmark_results_v2.csv"));

	const bool bExists = FPaths::FileExists(OutPath);
	FString Content;
	if (!bExists)
	{
		Content += TEXT("Timestamp,Tag,TargetLevel,WarmedUp,WarmupMs,MapLoadMs,FirstFrameTotalMs,MaxFrameTimeMs,DecodedSets,DecodedTextures,DecodeMs,UploadMs,BaseRamMB,PeakRamMB,SteadyRamMB,DeltaPeakRamMB,BaseVramMB,PeakVramMB,SteadyVramMB,DeltaPeakVramMB,VramBudgetMB,VTProducers,VTLatentLruMB,VTLatentVramMB,VTWeightsVramMB,VTPayloadRamMB,VTPagesProduced,VTPending,VTSaturated,VTLatencySamples,VTLatencyP50Ms,VTLatencyP95Ms,VTLatencyP99Ms,VTLatencyMaxMs\n");
	}
	Content += FString::Printf(
		TEXT("%s,%s,%s,%d,%.2f,%.2f,%.2f,%.2f,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%.2f,%.2f,%.2f,%.2f,%lld,%lld,%lld,%d,%.2f,%.2f,%.2f,%.2f\n"),
		*R.Timestamp, *R.Tag, *R.TargetLevel, R.bWarmedUp ? 1 : 0, R.WarmupMs,
		R.MapLoadMs, R.FirstFrameTotalMs, R.MaxFrameTimeMs,
		R.DecodedSetCount, R.DecodedTextureCount, R.TotalDecodeMs, R.TotalUploadMs,
		R.BaselineRamMB, R.PeakRamMB, R.SteadyRamMB, R.PeakRamMB - R.BaselineRamMB,
		R.BaselineVramMB, R.PeakVramMB, R.SteadyVramMB, R.PeakVramMB - R.BaselineVramMB,
		R.VramBudgetMB,
		R.VTActiveProducers, R.VTLatentLruMB, R.VTLatentVramMB, R.VTWeightsVramMB, R.VTPayloadRamMB,
		R.VTPagesProduced, R.VTPendingResponses, R.VTSaturatedResponses,
		R.VTLatencySamples, R.VTLatencyP50Ms, R.VTLatencyP95Ms, R.VTLatencyP99Ms, R.VTLatencyMaxMs);

	return FFileHelper::SaveStringToFile(
		Content, *OutPath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append);
}

void ANTCBenchmarkHUD::ShowToast(const FString& Message, const float DurationSeconds)
{
	ToastMessage = Message;
	ToastExpireTime = FPlatformTime::Seconds() + DurationSeconds;
}

void ANTCBenchmarkHUD::DrawHUD()
{
	Super::DrawHUD();
	if (!Canvas || !GEngine)
	{
		return;
	}

	const FString MapName = GetWorld() ? GetWorld()->GetMapName() : TEXT("None");
	FNTCRuntimeStats Stats;
	if (const UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
	{
		Stats = Sub->GetRuntimeStats();
	}

	double CurRamMB = 0.0;
	double CurVramMB = 0.0;
	double VramBudgetMB = 0.0;
	ENTCBenchmarkPhase Phase = ENTCBenchmarkPhase::Idle;
	bool bWarmedUp = false;
	float WarmupMs = 0.f;
	FNTCBenchmarkRecord Rec;

	if (const UNTCBenchmarkGameInstance* GI = Cast<UNTCBenchmarkGameInstance>(GetGameInstance()))
	{
		GI->SampleCurrentHardware(CurRamMB, CurVramMB, VramBudgetMB);
		Phase = GI->GetPhase();
		bWarmedUp = GI->IsDeviceWarmedUp();
		WarmupMs = GI->GetWarmupMs();
		Rec = GI->GetCurrentOrLastRecord();
	}
	else
	{
		const FPlatformMemoryStats MemStats = FPlatformMemory::GetStats();
		CurRamMB = static_cast<double>(MemStats.UsedPhysical) * BytesToMB;
	}

	const bool bShowToast = (FPlatformTime::Seconds() < ToastExpireTime && !ToastMessage.IsEmpty());
	const FNTCVTRuntimeStats VTStats = FNTCVTProducerModule::GetRuntimeStats();
	const float BoxX = 20.f;
	const float BoxY = 20.f;
	const float BoxW = 920.f;
	const float LineH = 22.f;
	const int32 Lines = bShowToast ? 8 : 7;
	const float BoxH = 18.f + Lines * LineH;
	DrawRect(FLinearColor(0.f, 0.f, 0.f, 0.72f), BoxX, BoxY, BoxW, BoxH);

	UFont* Font = GEngine->GetMediumFont();
	float Y = BoxY + 10.f;
	const float X = BoxX + 14.f;

	DrawText(FString::Printf(TEXT("Level: %s   |   State: %s   |   DX12 Warmup: %s (%.1f ms)"),
		*MapName, PhaseToString(Phase), bWarmedUp ? TEXT("YES") : TEXT("NO"), WarmupMs),
		FLinearColor::White, X, Y, Font);
	Y += LineH;

	DrawText(FString::Printf(TEXT("Load [%s]: MapLoad=%.1f ms | FirstFrameTotal=%.1f ms | MaxFrame=%.1f ms"),
		Rec.Tag.IsEmpty() ? TEXT("-") : *Rec.Tag, Rec.MapLoadMs, Rec.FirstFrameTotalMs, Rec.MaxFrameTimeMs),
		FLinearColor(0.55f, 0.9f, 1.f), X, Y, Font);
	Y += LineH;

	DrawText(FString::Printf(TEXT("NTC OnLoad: %d sets / %d tex | decode=%.2f ms | upload=%.2f ms"),
		Stats.DecodedSetCount, Stats.DecodedTextureCount, Stats.TotalDecodeMs, Stats.TotalUploadMs),
		FLinearColor(0.4f, 0.95f, 0.6f), X, Y, Font);
	Y += LineH;

	DrawText(FString::Printf(TEXT("PlanA VT: Prod=%d | LatentVRAM=%.1fMB (LRU=%.1fMB) | PayloadRAM=%.1fMB | Pages=%llu | P50/95/99=%.1f/%.1f/%.1fms"),
		VTStats.ActiveProducers,
		static_cast<double>(VTStats.LatentAllocatedVRAMBytes) * BytesToMB,
		static_cast<double>(VTStats.LatentCacheResidentBytes) * BytesToMB,
		static_cast<double>(VTStats.CompressedPayloadRAMBytes) * BytesToMB,
		VTStats.PagesProducedTotal,
		VTStats.PageLatencyP50Ms, VTStats.PageLatencyP95Ms, VTStats.PageLatencyP99Ms),
		FLinearColor(0.45f, 0.95f, 0.9f), X, Y, Font);
	Y += LineH;

	DrawText(FString::Printf(TEXT("RAM (MB): Cur=%.1f | WindowPeak=%.1f (Delta=+%.1f)"),
		CurRamMB, Rec.PeakRamMB, FMath::Max(0.0, Rec.PeakRamMB - Rec.BaselineRamMB)),
		FLinearColor(1.f, 0.88f, 0.35f), X, Y, Font);
	Y += LineH;

	DrawText(FString::Printf(TEXT("VRAM Local (MB): Cur=%.1f | WindowPeak=%.1f (Delta=+%.1f) | Budget=%.0f"),
		CurVramMB, Rec.PeakVramMB, FMath::Max(0.0, Rec.PeakVramMB - Rec.BaselineVramMB), VramBudgetMB),
		FLinearColor(1.f, 0.65f, 0.35f), X, Y, Font);
	Y += LineH;

	DrawText(TEXT("[1]NTC  [2]Standard  |  [W]Warmup DX12  [G]GC  [R]Snapshot CSV"),
		FLinearColor(0.8f, 0.85f, 0.95f), X, Y, Font);

	if (bShowToast)
	{
		Y += LineH;
		DrawText(ToastMessage, FLinearColor(0.4f, 0.95f, 1.f), X, Y, Font);
	}
}

ANTCBenchmarkPlayerController::ANTCBenchmarkPlayerController()
{
	if (BenchmarkLevels.Num() == 0)
	{
		BenchmarkLevels.Add(TEXT("/Game/Compare/L_Compare_NTC"));
		BenchmarkLevels.Add(TEXT("/Game/Compare/L_Compare_Standard"));
	}
}

void ANTCBenchmarkPlayerController::SetupInputComponent()
{
	Super::SetupInputComponent();
	if (!InputComponent)
	{
		return;
	}
	InputComponent->BindKey(EKeys::One, IE_Pressed, this, &ANTCBenchmarkPlayerController::OnKey1);
	InputComponent->BindKey(EKeys::Two, IE_Pressed, this, &ANTCBenchmarkPlayerController::OnKey2);
	InputComponent->BindKey(EKeys::Three, IE_Pressed, this, &ANTCBenchmarkPlayerController::OnKey3);
	InputComponent->BindKey(EKeys::Four, IE_Pressed, this, &ANTCBenchmarkPlayerController::OnKey4);
	InputComponent->BindKey(EKeys::G, IE_Pressed, this, &ANTCBenchmarkPlayerController::TriggerGarbageCollection);
	InputComponent->BindKey(EKeys::W, IE_Pressed, this, &ANTCBenchmarkPlayerController::TriggerWarmupDevice);
	InputComponent->BindKey(EKeys::R, IE_Pressed, this, &ANTCBenchmarkPlayerController::RecordSnapshotNow);
}

void ANTCBenchmarkPlayerController::SwitchToLevelIndex(const int32 Index)
{
	if (!BenchmarkLevels.IsValidIndex(Index) || BenchmarkLevels[Index].IsEmpty())
	{
		if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(GetHUD()))
		{
			BenchHUD->ShowToast(FString::Printf(TEXT("Level slot %d is not configured in DefaultGame.ini"), Index));
		}
		return;
	}

	const FString Tag = SlotTagForIndex(Index);
	if (UNTCBenchmarkGameInstance* GI = Cast<UNTCBenchmarkGameInstance>(GetGameInstance()))
	{
		GI->BeginLevelSwitch(Tag, BenchmarkLevels[Index]);
		return;
	}
	UGameplayStatics::OpenLevel(this, FName(*BenchmarkLevels[Index]));
}

void ANTCBenchmarkPlayerController::TriggerGarbageCollection()
{
	if (GEngine)
	{
		GEngine->ForceGarbageCollection(true);
	}
	if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(GetHUD()))
	{
		BenchHUD->ShowToast(TEXT("Forced Garbage Collection (GC)"));
	}
}

void ANTCBenchmarkPlayerController::TriggerWarmupDevice()
{
	float WarmupMs = 0.f;
	bool bOk = false;
	if (UNTCBenchmarkGameInstance* GI = Cast<UNTCBenchmarkGameInstance>(GetGameInstance()))
	{
		bOk = GI->TriggerWarmup(WarmupMs);
	}
	else if (GEngine)
	{
		if (UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
		{
			bOk = Sub->WarmupDevice(WarmupMs);
		}
	}
	if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(GetHUD()))
	{
		BenchHUD->ShowToast(bOk
			? FString::Printf(TEXT("DX12 Warmup OK: %.2f ms"), WarmupMs)
			: TEXT("DX12 Warmup FAILED (see LogNTC)"));
	}
}

void ANTCBenchmarkPlayerController::RecordSnapshotNow()
{
	if (UNTCBenchmarkGameInstance* GI = Cast<UNTCBenchmarkGameInstance>(GetGameInstance()))
	{
		const FString CsvPath = GI->RecordManualSnapshot(TEXT("ManualSnapshot"));
		if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(GetHUD()))
		{
			BenchHUD->ShowToast(FString::Printf(TEXT("Snapshot appended -> %s"), *FPaths::GetCleanFilename(CsvPath)));
		}
	}
}

ANTCBenchmarkGameMode::ANTCBenchmarkGameMode()
{
	HUDClass = ANTCBenchmarkHUD::StaticClass();
	PlayerControllerClass = ANTCBenchmarkPlayerController::StaticClass();
}
