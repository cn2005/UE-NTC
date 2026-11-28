#include "NTCAssetFactories.h"

#include "NTCMaterialBinding.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"
#include "NTCVirtualTextureLayer.h"

UNTCTextureSetFactory::UNTCTextureSetFactory()
{
	SupportedClass = UNTCTextureSet::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

UObject* UNTCTextureSetFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject*, FFeedbackContext*)
{
	UNTCTextureSet* TextureSet = NewObject<UNTCTextureSet>(InParent, InClass, InName, Flags);
	const ENTCChannelSemantic Semantics[] = {
		ENTCChannelSemantic::Albedo,
		ENTCChannelSemantic::Normal,
		ENTCChannelSemantic::Roughness,
		ENTCChannelSemantic::Metallic,
		ENTCChannelSemantic::AO,
		ENTCChannelSemantic::Emissive,
	};
	for (const ENTCChannelSemantic Semantic : Semantics)
	{
		FNTCChannelSlot Slot;
		Slot.Semantic = Semantic;
		Slot.ParameterName = NTCDefaultParameterName(Semantic);
		TextureSet->Channels.Add(Slot);
	}
	return TextureSet;
}

UNTCMaterialBindingFactory::UNTCMaterialBindingFactory()
{
	SupportedClass = UNTCMaterialBinding::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

UObject* UNTCMaterialBindingFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject*, FFeedbackContext*)
{
	return NewObject<UNTCMaterialBinding>(InParent, InClass, InName, Flags);
}

UNTCVirtualTextureLayerFactory::UNTCVirtualTextureLayerFactory()
{
	SupportedClass = UNTCVirtualTextureLayer::StaticClass();
	bCreateNew = true;
	bEditAfterNew = true;
}

UObject* UNTCVirtualTextureLayerFactory::FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject*, FFeedbackContext*)
{
	return NewObject<UNTCVirtualTextureLayer>(InParent, InClass, InName, Flags);
}
