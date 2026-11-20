// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCBenchmarkMode.h"

#include "NTCSubsystem.h"

#include "Components/InputComponent.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "HAL/PlatformMemory.h"
#include "InputCoreTypes.h"
#include "Kismet/GameplayStatics.h"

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

	const FPlatformMemoryStats MemStats = FPlatformMemory::GetStats();
	const double PhysMB = static_cast<double>(MemStats.UsedPhysical) / (1024.0 * 1024.0);
	const double PeakMB = static_cast<double>(MemStats.PeakUsedPhysical) / (1024.0 * 1024.0);

	const float BoxX = 20.f;
	const float BoxY = 20.f;
	const float BoxW = 640.f;
	const float BoxH = (FPlatformTime::Seconds() < ToastExpireTime) ? 132.f : 110.f;
	DrawRect(FLinearColor(0.f, 0.f, 0.f, 0.65f), BoxX, BoxY, BoxW, BoxH);

	UFont* Font = GEngine->GetMediumFont();
	float Y = BoxY + 10.f;
	const float X = BoxX + 14.f;
	const float LineH = 22.f;

	DrawText(FString::Printf(TEXT("Level: %s"), *MapName), FLinearColor::White, X, Y, Font);
	Y += LineH;
	DrawText(FString::Printf(TEXT("NTC Decoded: %d sets / %d textures"), Stats.DecodedSetCount, Stats.DecodedTextureCount), FLinearColor(0.4f, 0.95f, 0.6f), X, Y, Font);
	Y += LineH;
	DrawText(FString::Printf(TEXT("NTC Time: decode=%.2f ms | upload=%.2f ms | total=%.2f ms (last=%.2f ms)"),
		Stats.TotalDecodeMs, Stats.TotalUploadMs, Stats.TotalDecodeMs + Stats.TotalUploadMs, Stats.LastDecodeMs),
		FLinearColor(1.f, 0.88f, 0.35f), X, Y, Font);
	Y += LineH;
	DrawText(FString::Printf(TEXT("Process RAM: %.1f MB (Peak %.1f MB)   |   [1/2/3] Switch  [G] GC  [W] Warmup"), PhysMB, PeakMB),
		FLinearColor(0.8f, 0.88f, 1.f), X, Y, Font);

	if (FPlatformTime::Seconds() < ToastExpireTime && !ToastMessage.IsEmpty())
	{
		Y += LineH;
		DrawText(ToastMessage, FLinearColor(0.4f, 0.85f, 1.f), X, Y, Font);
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
	InputComponent->BindKey(EKeys::G, IE_Pressed, this, &ANTCBenchmarkPlayerController::TriggerGarbageCollection);
	InputComponent->BindKey(EKeys::W, IE_Pressed, this, &ANTCBenchmarkPlayerController::TriggerWarmupDevice);
}

void ANTCBenchmarkPlayerController::SwitchToLevelIndex(const int32 Index)
{
	if (!BenchmarkLevels.IsValidIndex(Index) || BenchmarkLevels[Index].IsEmpty())
	{
		if (ANTCBenchmarkHUD* BenchHUD = Cast<ANTCBenchmarkHUD>(GetHUD()))
		{
			BenchHUD->ShowToast(FString::Printf(TEXT("Level slot %d is not configured in DefaultGame.ini"), Index + 1));
		}
		return;
	}
	if (GEngine)
	{
		if (UNTCSubsystem* Sub = GEngine->GetEngineSubsystem<UNTCSubsystem>())
		{
			Sub->ResetRuntimeStats();
		}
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
	if (GEngine)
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

ANTCBenchmarkGameMode::ANTCBenchmarkGameMode()
{
	HUDClass = ANTCBenchmarkHUD::StaticClass();
	PlayerControllerClass = ANTCBenchmarkPlayerController::StaticClass();
}
