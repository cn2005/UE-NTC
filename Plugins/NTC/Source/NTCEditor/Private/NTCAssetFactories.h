#pragma once

#include "CoreMinimal.h"
#include "Factories/Factory.h"
#include "NTCAssetFactories.generated.h"

UCLASS()
class NTCEDITOR_API UNTCTextureSetFactory : public UFactory
{
	GENERATED_BODY()

public:
	UNTCTextureSetFactory();

	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};

UCLASS()
class NTCEDITOR_API UNTCMaterialBindingFactory : public UFactory
{
	GENERATED_BODY()

public:
	UNTCMaterialBindingFactory();

	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};

UCLASS()
class NTCEDITOR_API UNTCVirtualTextureLayerFactory : public UFactory
{
	GENERATED_BODY()

public:
	UNTCVirtualTextureLayerFactory();

	virtual UObject* FactoryCreateNew(UClass* InClass, UObject* InParent, FName InName, EObjectFlags Flags, UObject* Context, FFeedbackContext* Warn) override;
};
