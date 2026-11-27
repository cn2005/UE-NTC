#pragma once

#include "Components/ActorComponent.h"
#include "CoreMinimal.h"
#include "Materials/MaterialLayersFunctions.h"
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

	/** 可选：指定映射的槽位索引（>=0 时精确匹配该槽；-1 时按 Semantic 匹配）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	int32 SlotIndex = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	FName ParameterName;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TEnumAsByte<EMaterialParameterAssociation> ParameterAssociation = GlobalParameter;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	int32 ParameterLayerIndex = INDEX_NONE;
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

#if WITH_EDITORONLY_DATA
	/** 仅编辑器记录：该绑定对应的原始材质（供整关自动绑定匹配用；打包时剥离，不引入源贴图 Cook 依赖）。 */
	UPROPERTY(VisibleAnywhere, Category = "NTC")
	TSoftObjectPtr<UMaterialInterface> SourceMaterial;
#endif

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TArray<FNTCParameterRemap> ParameterRemap;

	UPROPERTY(VisibleAnywhere, Transient, BlueprintReadOnly, Category = "NTC")
	TObjectPtr<UMaterialInstanceDynamic> MaterialInstance;

#if WITH_EDITOR
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;
#endif

	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool EnsureDecoded();

	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool ApplyToMaterial();
};

/** 多材质槽 / 多 MeshComponent 挂载条目。 */
USTRUCT(BlueprintType)
struct FNTCActorMaterialSlot
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TObjectPtr<UNTCMaterialBinding> Binding = nullptr;

	/** 可选：目标 MeshComponent 名；空则应用到该 Actor 上所有 MeshComponent 的对应槽位。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	FName ComponentName = NAME_None;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC", meta = (ClampMin = "0"))
	int32 MaterialSlotIndex = 0;
};

/**
 * 在 BeginPlay 自动调用 UNTCMaterialBinding::ApplyToMaterial 并将 MID 赋给同 Actor 的 MeshComponent。
 * 兼容单槽（Binding + MaterialSlotIndex）与多槽/多组件（AdditionalBindings），让复杂场景开箱即用。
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

	/** 多材质槽或多 MeshComponent Actor 使用的绑定列表。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TArray<FNTCActorMaterialSlot> AdditionalBindings;

protected:
	virtual void BeginPlay() override;
};
