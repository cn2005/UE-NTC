#include "NTCMaterialBinding.h"

#include "NTCLog.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"

#include "Components/MeshComponent.h"
#include "Engine/Texture2D.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/AssetRegistryTagsContext.h"

namespace
{

const TCHAR* ModeLabel(const ENTCInferenceMode Mode)
{
	switch (Mode)
	{
	case ENTCInferenceMode::None: return TEXT("None");
	case ENTCInferenceMode::OnLoad: return TEXT("OnLoad");
	case ENTCInferenceMode::OnSample: return TEXT("OnSample");
	case ENTCInferenceMode::Mixed: return TEXT("Mixed");
	default: return TEXT("Unknown");
	}
}

FMaterialParameterInfo ResolveParameterInfo(const UNTCMaterialBinding& Binding, const UNTCTextureSet& TextureSet, const int32 SlotIndex)
{
	const FNTCChannelSlot& Slot = TextureSet.Channels[SlotIndex];
	// 优先精确匹配 SlotIndex 的 remap，再回退到按 Semantic 匹配的 remap。
	for (const FNTCParameterRemap& Remap : Binding.ParameterRemap)
	{
		if (Remap.SlotIndex == SlotIndex && !Remap.ParameterName.IsNone())
		{
			return FMaterialParameterInfo(Remap.ParameterName, Remap.ParameterAssociation, Remap.ParameterLayerIndex);
		}
	}
	for (const FNTCParameterRemap& Remap : Binding.ParameterRemap)
	{
		if (Remap.SlotIndex == INDEX_NONE && Remap.Semantic == Slot.Semantic && !Remap.ParameterName.IsNone())
		{
			return FMaterialParameterInfo(Remap.ParameterName, Remap.ParameterAssociation, Remap.ParameterLayerIndex);
		}
	}
	const FName Name = !Slot.ParameterName.IsNone() ? Slot.ParameterName : NTCDefaultParameterName(Slot.Semantic);
	return FMaterialParameterInfo(Name, Slot.ParameterAssociation, Slot.ParameterLayerIndex);
}

} // namespace

bool UNTCMaterialBinding::EnsureDecoded()
{
	if (Mode != ENTCInferenceMode::OnLoad)
	{
		if (Mode == ENTCInferenceMode::OnSample || Mode == ENTCInferenceMode::Mixed)
		{
			UE_LOG(LogNTC, Error, TEXT("Mode=%s Asset=%s API=DX12 Phase=Decode refused: v1 only decodes OnLoad"), ModeLabel(Mode), *GetName());
		}
		return false;
	}
	return TextureSet && TextureSet->EnsureDecoded();
}

bool UNTCMaterialBinding::ApplyToMaterial()
{
	const TCHAR* const ModeName = ModeLabel(Mode);
	if (Mode == ENTCInferenceMode::OnSample || Mode == ENTCInferenceMode::Mixed)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=%s Asset=%s API=DX12 Phase=Apply refused: v1 only runs None and OnLoad"), ModeName, *GetName());
		return false;
	}
	if (Mode == ENTCInferenceMode::None)
	{
		UE_LOG(LogNTC, Display, TEXT("Mode=None Asset=%s API=DX12 Phase=Apply skipped"), *GetName());
		return true;
	}
	if (!TextureSet)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply missing TextureSet"), *GetName());
		return false;
	}
	if (!TextureSet->EnsureDecoded())
	{
		return false;
	}
	if (!ParentMaterial && !MaterialInstance)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply missing ParentMaterial"), *GetName());
		return false;
	}
	if (!MaterialInstance)
	{
		MaterialInstance = UMaterialInstanceDynamic::Create(ParentMaterial, this);
	}
	if (!MaterialInstance)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply failed to create MID"), *GetName());
		return false;
	}

	int32 Applied = 0;
	for (int32 SlotIndex = 0; SlotIndex < TextureSet->Channels.Num(); ++SlotIndex)
	{
		const FNTCChannelSlot& Slot = TextureSet->Channels[SlotIndex];
		UTexture2D* Texture = TextureSet->GetTextureBySlot(SlotIndex);
		if (!Texture)
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply no decoded texture for slot %d (%s)"),
				*GetName(), SlotIndex, *TextureSet->GetChannelKeyForSlot(SlotIndex));
			continue;
		}
		const FMaterialParameterInfo ParamInfo = ResolveParameterInfo(*this, *TextureSet, SlotIndex);
		if (ParamInfo.Name.IsNone())
		{
			continue;
		}
		MaterialInstance->SetTextureParameterValueByInfo(ParamInfo, Texture);
		++Applied;
	}
	if (Applied == 0)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply wrote no parameters"), *GetName());
		return false;
	}
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply parameters=%d"), *GetName(), Applied);
	return true;
}

#if WITH_EDITOR
void UNTCMaterialBinding::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);
	if (!SourceMaterial.IsNull())
	{
		const FString SourcePkg = SourceMaterial.ToSoftObjectPath().GetLongPackageName();
		if (!SourcePkg.IsEmpty())
		{
			Context.AddTag(UObject::FAssetRegistryTag(TEXT("NTC.SourceMaterial"), SourcePkg, UObject::FAssetRegistryTag::TT_Hidden));
		}
	}
}
#endif

void UNTCMaterialBindingComponent::BeginPlay()
{
	Super::BeginPlay();

	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}

	auto ApplyEntry = [Owner](UNTCMaterialBinding* EntryBinding, const FName TargetComponentName, const int32 SlotIdx)
	{
		if (!EntryBinding || !EntryBinding->ApplyToMaterial() || !EntryBinding->MaterialInstance)
		{
			return;
		}
		TInlineComponentArray<UMeshComponent*> Meshes(Owner);
		for (UMeshComponent* Mesh : Meshes)
		{
			if (!Mesh)
			{
				continue;
			}
			if (!TargetComponentName.IsNone() && Mesh->GetFName() != TargetComponentName)
			{
				continue;
			}
			if (SlotIdx >= 0 && SlotIdx < Mesh->GetNumMaterials())
			{
				Mesh->SetMaterial(SlotIdx, EntryBinding->MaterialInstance);
			}
			if (TargetComponentName.IsNone())
			{
				break;
			}
		}
	};

	if (Binding)
	{
		ApplyEntry(Binding, NAME_None, MaterialSlotIndex);
	}
	for (const FNTCActorMaterialSlot& Entry : AdditionalBindings)
	{
		ApplyEntry(Entry.Binding, Entry.ComponentName, Entry.MaterialSlotIndex);
	}
	if (!Binding && AdditionalBindings.Num() == 0)
	{
		UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=BeginPlay missing Binding"), *GetNameSafe(Owner));
	}
}
