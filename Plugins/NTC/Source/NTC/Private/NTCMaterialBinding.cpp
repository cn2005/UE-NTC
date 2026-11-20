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

FName ResolveParameterName(const UNTCMaterialBinding& Binding, const UNTCTextureSet& TextureSet, const ENTCChannelSemantic Semantic)
{
	for (const FNTCParameterRemap& Remap : Binding.ParameterRemap)
	{
		if (Remap.Semantic == Semantic && !Remap.ParameterName.IsNone())
		{
			return Remap.ParameterName;
		}
	}
	for (const FNTCChannelSlot& Slot : TextureSet.Channels)
	{
		if (Slot.Semantic == Semantic && !Slot.ParameterName.IsNone())
		{
			return Slot.ParameterName;
		}
	}
	return NTCDefaultParameterName(Semantic);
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
	for (const FNTCChannelSlot& Slot : TextureSet->Channels)
	{
		UTexture2D* Texture = TextureSet->GetTextureBySemantic(Slot.Semantic);
		if (!Texture)
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Apply no decoded texture for %s"), *GetName(), NTCCanonicalSemanticKey(Slot.Semantic));
			continue;
		}
		const FName ParameterName = ResolveParameterName(*this, *TextureSet, Slot.Semantic);
		MaterialInstance->SetTextureParameterValue(ParameterName, Texture);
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
