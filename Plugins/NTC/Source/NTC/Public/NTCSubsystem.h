#pragma once

#include "CoreMinimal.h"
#include "Subsystems/EngineSubsystem.h"
#include "NTCSubsystem.generated.h"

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
};
