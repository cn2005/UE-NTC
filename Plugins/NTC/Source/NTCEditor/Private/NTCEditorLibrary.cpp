#include "NTCEditorLibrary.h"

#include "NTCBindFolder.h"
#include "NTCCompressJob.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/MeshComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Materials/MaterialInterface.h"

bool UNTCEditorLibrary::CompressTextureSetSync(UNTCTextureSet* TextureSet, FString& OutError)
{
	return NTCEditor_CompressSync(TextureSet, OutError);
}

void UNTCEditorLibrary::BindFolder(const FString& FolderPath, const bool bShowDialog, const bool bAutoQueueCompress)
{
	NTCEditor_BindFolder(FolderPath, bShowDialog, bAutoQueueCompress);
}

int32 UNTCEditorLibrary::BindLevelActors(UWorld* World)
{
	if (!World)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=None API=None Phase=BindLevel World is null"));
		return 0;
	}

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.ClassPaths.Add(UNTCMaterialBinding::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> BindingAssets;
	Registry.GetAssets(Filter, BindingAssets);

	TMap<FSoftObjectPath, UNTCMaterialBinding*> BindingBySource;
	for (const FAssetData& Asset : BindingAssets)
	{
		UNTCMaterialBinding* Binding = Cast<UNTCMaterialBinding>(Asset.GetAsset());
		if (!Binding || !Binding->ParentMaterial || !Binding->TextureSet)
		{
			continue;
		}
		if (!Binding->SourceMaterial.IsNull())
		{
			BindingBySource.Add(Binding->SourceMaterial.ToSoftObjectPath(), Binding);
		}
	}

	int32 BoundActors = 0;
	int32 BoundSlots = 0;
	for (TActorIterator<AActor> It(World); It; ++It)
	{
		AActor* Actor = *It;
		if (!Actor)
		{
			continue;
		}
		TInlineComponentArray<UMeshComponent*> Meshes(Actor);
		TArray<FNTCActorMaterialSlot> MatchedSlots;

		for (UMeshComponent* Mesh : Meshes)
		{
			if (!Mesh)
			{
				continue;
			}
			const int32 NumMaterials = Mesh->GetNumMaterials();
			for (int32 SlotIdx = 0; SlotIdx < NumMaterials; ++SlotIdx)
			{
				UMaterialInterface* Mat = Mesh->GetMaterial(SlotIdx);
				if (!Mat)
				{
					continue;
				}
				UNTCMaterialBinding** Found = BindingBySource.Find(FSoftObjectPath(Mat));
				if (!Found || !*Found)
				{
					continue;
				}
				// 将静态槽位替换为剥离版 ParentMaterial，断开对原 MI 与源贴图的 Cook 硬引用。
				Mesh->SetMaterial(SlotIdx, (*Found)->ParentMaterial);

				FNTCActorMaterialSlot Entry;
				Entry.Binding = *Found;
				Entry.ComponentName = Mesh->GetFName();
				Entry.MaterialSlotIndex = SlotIdx;
				MatchedSlots.Add(Entry);
			}
		}

		if (MatchedSlots.Num() == 0)
		{
			continue;
		}

		UNTCMaterialBindingComponent* Comp = Actor->FindComponentByClass<UNTCMaterialBindingComponent>();
		if (!Comp)
		{
			Comp = NewObject<UNTCMaterialBindingComponent>(Actor, TEXT("NTCMaterialBinding"));
			Actor->AddInstanceComponent(Comp);
			Comp->RegisterComponent();
		}
		Comp->Binding = nullptr;
		Comp->AdditionalBindings = MoveTemp(MatchedSlots);
		Actor->MarkPackageDirty();
		++BoundActors;
		BoundSlots += Comp->AdditionalBindings.Num();
	}

	World->MarkPackageDirty();
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=BindLevel actors=%d slots=%d"),
		*World->GetName(), BoundActors, BoundSlots);
	return BoundSlots;
}
