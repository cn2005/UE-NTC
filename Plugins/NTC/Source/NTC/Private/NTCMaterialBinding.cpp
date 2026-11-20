#include "NTCMaterialBinding.h"

#include "NTCLog.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"

#include "Components/MeshComponent.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"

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

void UNTCMaterialBindingComponent::BeginPlay()
{
	Super::BeginPlay();

	if (!Binding)
	{
		UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=BeginPlay missing Binding"), *GetNameSafe(GetOwner()));
		return;
	}
	if (!Binding->ApplyToMaterial() || !Binding->MaterialInstance)
	{
		return;
	}
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		return;
	}
	if (UMeshComponent* Mesh = Owner->FindComponentByClass<UMeshComponent>())
	{
		Mesh->SetMaterial(MaterialSlotIndex, Binding->MaterialInstance);
		UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=BeginPlay applied MID to %s slot %d"),
			*Binding->GetName(), *Owner->GetName(), MaterialSlotIndex);
	}
}
