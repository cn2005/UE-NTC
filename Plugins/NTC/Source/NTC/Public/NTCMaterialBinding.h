#pragma once

#include "Components/ActorComponent.h"
#include "CoreMinimal.h"
#include "NTCInferenceMode.h"
#include "NTCSemantic.h"
#include "NTCMaterialBinding.generated.h"

class UMaterialInstanceDynamic;
class UMaterialInterface;
class UNTCTextureSet;

USTRUCT(BlueprintType)
struct FNTCParameterRemap
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	FName ParameterName;
};

/**
 * L1：On-Load 的消费者。不新建材质类，把解出来的 BCn 写进现有材质的 MID。
 * OnSample / Mixed 在这里直接拒绝，不往这个类里塞 MLP。
 */
UCLASS(BlueprintType)
class NTC_API UNTCMaterialBinding : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	ENTCInferenceMode Mode = ENTCInferenceMode::OnLoad;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TObjectPtr<UNTCTextureSet> TextureSet;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TObjectPtr<UMaterialInterface> ParentMaterial;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TArray<FNTCParameterRemap> ParameterRemap;

	UPROPERTY(VisibleAnywhere, Transient, BlueprintReadOnly, Category = "NTC")
	TObjectPtr<UMaterialInstanceDynamic> MaterialInstance;

	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool EnsureDecoded();

	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool ApplyToMaterial();
};

/**
 * 在 BeginPlay 自动调用 UNTCMaterialBinding::ApplyToMaterial 并将 MID 赋给同 Actor 的 MeshComponent。
 * 让关卡在 PIE 与打包运行时开箱即用，无需手写蓝图胶水。
 */
UCLASS(ClassGroup = (NTC), meta = (BlueprintSpawnableComponent))
class NTC_API UNTCMaterialBindingComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TObjectPtr<UNTCMaterialBinding> Binding;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC", meta = (ClampMin = "0"))
	int32 MaterialSlotIndex = 0;

protected:
	virtual void BeginPlay() override;
};
