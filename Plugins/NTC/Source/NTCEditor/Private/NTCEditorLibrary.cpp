#include "NTCEditorLibrary.h"

#include "NTCBindFolder.h"
#include "NTCCompressJob.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"
#include "NTCVTLayerLayout.h"
#include "NTCVirtualTextureLayer.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/MeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"

namespace
{

void CollectBindingsBySource(const FString& BindingFolderFilter, TMap<FSoftObjectPath, UNTCMaterialBinding*>& OutMap)
{
	OutMap.Reset();
	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.ClassPaths.Add(UNTCMaterialBinding::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	if (!BindingFolderFilter.IsEmpty())
	{
		Filter.PackagePaths.Add(FName(*BindingFolderFilter));
		Filter.bRecursivePaths = true;
	}
	TArray<FAssetData> BindingAssets;
	Registry.GetAssets(Filter, BindingAssets);

	for (const FAssetData& Asset : BindingAssets)
	{
		UNTCMaterialBinding* Binding = Cast<UNTCMaterialBinding>(Asset.GetAsset());
		if (!Binding || !Binding->ParentMaterial || !Binding->TextureSet)
		{
			continue;
		}
		if (!Binding->SourceMaterial.IsNull())
		{
			OutMap.Add(Binding->SourceMaterial.ToSoftObjectPath(), Binding);
		}
	}
}

} // namespace

bool UNTCEditorLibrary::CompressTextureSetSync(UNTCTextureSet* TextureSet, FString& OutError)
{
	return NTCEditor_CompressSync(TextureSet, OutError);
}

FNTCPreflightReport UNTCEditorLibrary::AnalyzeFolder(const FString& FolderPath, const bool bShowDialog)
{
	return NTCEditor_AnalyzeFolder(FolderPath, bShowDialog);
}

bool UNTCEditorLibrary::BindFolder(
	const FString& FolderPath,
	const bool bShowDialog,
	const bool bAutoQueueCompress,
	const bool bIgnorePreflightGate)
{
	return NTCEditor_BindFolder(FolderPath, bShowDialog, bAutoQueueCompress, bIgnorePreflightGate);
}

int32 UNTCEditorLibrary::BindLevelActors(UWorld* World, const FString& BindingFolderFilter)
{
	if (!World)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=None API=None Phase=BindLevel World is null"));
		return 0;
	}

	TMap<FSoftObjectPath, UNTCMaterialBinding*> BindingBySource;
	CollectBindingsBySource(BindingFolderFilter, BindingBySource);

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

int32 UNTCEditorLibrary::ReplaceStaticMeshMaterialsWithNTC(const FString& FolderPath, const FString& BindingFolderFilter)
{
	if (FolderPath.IsEmpty())
	{
		return 0;
	}

	TMap<FSoftObjectPath, UNTCMaterialBinding*> BindingBySource;
	CollectBindingsBySource(BindingFolderFilter, BindingBySource);
	if (BindingBySource.Num() == 0)
	{
		return 0;
	}

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.PackagePaths.Add(FName(*FolderPath));
	Filter.bRecursivePaths = true;
	Filter.ClassPaths.Add(UStaticMesh::StaticClass()->GetClassPathName());
	TArray<FAssetData> MeshAssets;
	Registry.GetAssets(Filter, MeshAssets);

	int32 ReplacedMeshes = 0;
	int32 ReplacedSlots = 0;
	for (const FAssetData& Asset : MeshAssets)
	{
		UStaticMesh* StaticMesh = Cast<UStaticMesh>(Asset.GetAsset());
		if (!StaticMesh)
		{
			continue;
		}
		bool bMeshModified = false;
		const TArray<FStaticMaterial>& StaticMats = StaticMesh->GetStaticMaterials();
		for (int32 SlotIdx = 0; SlotIdx < StaticMats.Num(); ++SlotIdx)
		{
			UMaterialInterface* Mat = StaticMats[SlotIdx].MaterialInterface;
			if (!Mat)
			{
				continue;
			}
			if (UNTCMaterialBinding** Found = BindingBySource.Find(FSoftObjectPath(Mat)))
			{
				if (*Found && (*Found)->ParentMaterial)
				{
					StaticMesh->SetMaterial(SlotIdx, (*Found)->ParentMaterial);
					bMeshModified = true;
					++ReplacedSlots;
				}
			}
		}
		if (bMeshModified)
		{
			StaticMesh->MarkPackageDirty();
			++ReplacedMeshes;
		}
	}

	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=ReplaceMeshMats meshes=%d slots=%d"),
		*FolderPath, ReplacedMeshes, ReplacedSlots);
	return ReplacedSlots;
}

namespace
{

FString SanitizeAssetToken(const FString& Raw)
{
	FString Out;
	Out.Reserve(Raw.Len());
	for (const TCHAR Ch : Raw)
	{
		if (FChar::IsAlnum(Ch) || Ch == TEXT('_'))
		{
			Out.AppendChar(Ch);
		}
		else
		{
			Out.AppendChar(TEXT('_'));
		}
	}
	return Out.IsEmpty() ? TEXT("Slot") : Out;
}

FString ResolveOutputFolder(const FString& RequestedFolder, const UObject* FallbackOwner)
{
	FString Folder = RequestedFolder;
	Folder.RemoveFromEnd(TEXT("/"));
	if (!Folder.IsEmpty() && FPackageName::IsValidLongPackageName(Folder))
	{
		return Folder;
	}
	if (FallbackOwner && FallbackOwner->GetOutermost())
	{
		const FString OwnerPkg = FallbackOwner->GetOutermost()->GetName();
		const FString OwnerPath = FPackageName::GetLongPackagePath(OwnerPkg);
		if (!OwnerPath.IsEmpty() && FPackageName::IsValidLongPackageName(OwnerPath))
		{
			return OwnerPath;
		}
	}
	return FString();
}

template <typename TAsset>
TAsset* FindOrCreatePackageAsset(const FString& Folder, const FString& AssetName, bool& bOutCreated)
{
	bOutCreated = false;
	const FString PackageName = Folder / AssetName;
	UPackage* Package = CreatePackage(*PackageName);
	if (!Package)
	{
		return nullptr;
	}
	Package->FullyLoad();

	if (TAsset* Existing = FindObject<TAsset>(Package, *AssetName))
	{
		return Existing;
	}

	TAsset* Created = NewObject<TAsset>(Package, TAsset::StaticClass(), *AssetName, RF_Public | RF_Standalone | RF_Transactional);
	if (Created)
	{
		FAssetRegistryModule::AssetCreated(Created);
		bOutCreated = true;
	}
	return Created;
}

} // namespace

TArray<UNTCVirtualTextureLayer*> UNTCEditorLibrary::CreateVirtualTextureLayersForSet(
	UNTCTextureSet* TextureSet,
	const FString& OutputFolder,
	const int32 TileSize,
	const int32 TileBorderSize,
	const bool bWrapBorder)
{
	TArray<UNTCVirtualTextureLayer*> Results;
	if (!TextureSet)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=None API=Editor Phase=CreateVTLayers TextureSet is null"));
		return Results;
	}

	const FString DestFolder = ResolveOutputFolder(OutputFolder, TextureSet);
	if (DestFolder.IsEmpty())
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTLayers invalid OutputFolder '%s'"),
			*TextureSet->GetName(), *OutputFolder);
		return Results;
	}

	const int32 NumSlots = FMath::Min(TextureSet->Channels.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);
	if (TextureSet->Channels.Num() > FNTCVTLayerLayout::MaxLayersPerProducer)
	{
		UE_LOG(LogNTC, Warning, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTLayers clamping %d channels to MaxLayersPerProducer=%d"),
			*TextureSet->GetName(), TextureSet->Channels.Num(), FNTCVTLayerLayout::MaxLayersPerProducer);
	}

	const FString SetToken = SanitizeAssetToken(TextureSet->GetName());
	int32 CreatedCount = 0;
	int32 UpdatedCount = 0;

	for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
	{
		const FNTCChannelSlot& Slot = TextureSet->Channels[SlotIdx];
		const FName EffectiveParamName = Slot.ParameterName.IsNone()
			? NTCDefaultParameterName(Slot.Semantic)
			: Slot.ParameterName;
		const FString SlotToken = SanitizeAssetToken(EffectiveParamName.ToString());
		const FString AssetName = FString::Printf(TEXT("VTL_%s_%02d_%s"), *SetToken, SlotIdx, *SlotToken);

		bool bCreated = false;
		UNTCVirtualTextureLayer* Layer = FindOrCreatePackageAsset<UNTCVirtualTextureLayer>(DestFolder, AssetName, bCreated);
		if (!Layer)
		{
			UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTLayers failed to create %s/%s"),
				*TextureSet->GetName(), *DestFolder, *AssetName);
			continue;
		}

		Layer->Modify();
		Layer->TextureSet = TextureSet;
		Layer->SlotIndex = SlotIdx;
		Layer->TileSize = TileSize;
		Layer->TileBorderSize = TileBorderSize;
		Layer->bWrapBorder = bWrapBorder;
		Layer->VirtualTextureStreaming = true;
		Layer->SRGB = NTCIsSRGB(Slot.Semantic);
		if (Slot.Semantic == ENTCChannelSemantic::Normal)
		{
			Layer->CompressionSettings = TC_Normalmap;
		}
		else if (NTCChannelCount(Slot.Semantic, /*bHasAlpha=*/false) == 1)
		{
			Layer->CompressionSettings = TC_Grayscale;
		}
		else
		{
			Layer->CompressionSettings = Layer->SRGB ? TC_Default : TC_Masks;
		}

#if WITH_EDITORONLY_DATA
		// 仅当源图本身启用了 VirtualTextureStreaming 时填入 PA5 回退槽，避免非 VT 源图引起采样器类型不匹配。
		Layer->FallbackSourceVT = (Slot.Source && Slot.Source->VirtualTextureStreaming) ? Slot.Source.Get() : nullptr;
#endif

		Layer->UpdateResource();
		Layer->MarkPackageDirty();
		Results.Add(Layer);
		if (bCreated)
		{
			++CreatedCount;
		}
		else
		{
			++UpdatedCount;
		}
	}

	UE_LOG(LogNTC, Display, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTLayers folder=%s total=%d created=%d updated=%d"),
		*TextureSet->GetName(), *DestFolder, Results.Num(), CreatedCount, UpdatedCount);
	return Results;
}

UMaterialInstanceConstant* UNTCEditorLibrary::CreateVirtualTextureMaterialInstance(
	UMaterialInterface* SourceOrParentMaterial,
	UNTCTextureSet* TextureSet,
	const FString& OutputFolder,
	const FString& AssetName,
	const int32 TileSize,
	const int32 TileBorderSize,
	const bool bWrapBorder)
{
	if (!SourceOrParentMaterial || !TextureSet)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=None API=Editor Phase=CreateVTMaterial invalid SourceOrParentMaterial or TextureSet"));
		return nullptr;
	}

	const FString DestFolder = ResolveOutputFolder(OutputFolder, TextureSet);
	if (DestFolder.IsEmpty())
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTMaterial invalid OutputFolder '%s'"),
			*TextureSet->GetName(), *OutputFolder);
		return nullptr;
	}

	const TArray<UNTCVirtualTextureLayer*> Layers = CreateVirtualTextureLayersForSet(
		TextureSet, DestFolder, TileSize, TileBorderSize, bWrapBorder);
	if (Layers.Num() == 0)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTMaterial no VT layers were created"),
			*TextureSet->GetName());
		return nullptr;
	}

	const FString FinalName = AssetName.IsEmpty()
		? FString::Printf(TEXT("MI_%s_NTCVT"), *SanitizeAssetToken(SourceOrParentMaterial->GetName()))
		: SanitizeAssetToken(AssetName);

	bool bCreated = false;
	UMaterialInstanceConstant* MI = FindOrCreatePackageAsset<UMaterialInstanceConstant>(DestFolder, FinalName, bCreated);
	if (!MI)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTMaterial failed to create %s/%s"),
			*TextureSet->GetName(), *DestFolder, *FinalName);
		return nullptr;
	}

	MI->Modify();
	if (UMaterialInstanceConstant* SourceMIC = Cast<UMaterialInstanceConstant>(SourceOrParentMaterial))
	{
		UMaterial* BaseMaterial = SourceMIC->GetMaterial();
		MI->SetParentEditorOnly(BaseMaterial ? static_cast<UMaterialInterface*>(BaseMaterial) : SourceOrParentMaterial, /*bRecacheStaticPermutation=*/false);
		MI->CopyMaterialUniformParametersEditorOnly(SourceMIC, /*bIncludeStaticParams=*/true);
		MI->BasePropertyOverrides = SourceMIC->BasePropertyOverrides;
	}
	else
	{
		MI->SetParentEditorOnly(SourceOrParentMaterial, /*bRecacheStaticPermutation=*/false);
	}

	// 将每个槽位的 UNTCVirtualTextureLayer 写入材质实例参数，同时检查目标参数是否为 VT 采样器。
	TArray<FMaterialParameterInfo> AvailableTexParams;
	TArray<FGuid> AvailableTexGuids;
	MI->GetAllTextureParameterInfo(AvailableTexParams, AvailableTexGuids);

	int32 BoundCount = 0;
	for (int32 SlotIdx = 0; SlotIdx < Layers.Num() && SlotIdx < TextureSet->Channels.Num(); ++SlotIdx)
	{
		UNTCVirtualTextureLayer* Layer = Layers[SlotIdx];
		if (!Layer)
		{
			continue;
		}
		const FNTCChannelSlot& Slot = TextureSet->Channels[SlotIdx];
		const FName ParamName = Slot.ParameterName.IsNone()
			? NTCDefaultParameterName(Slot.Semantic)
			: Slot.ParameterName;
		const FMaterialParameterInfo ParamInfo(ParamName, Slot.ParameterAssociation, Slot.ParameterLayerIndex);

		const bool bParamFound = AvailableTexParams.Contains(ParamInfo);
		if (!bParamFound)
		{
			UE_LOG(LogNTC, Warning,
				TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTMaterial parameter '%s' (assoc=%d layer=%d) not found on parent '%s'; still writing override."),
				*MI->GetName(), *ParamName.ToString(), static_cast<int32>(Slot.ParameterAssociation), Slot.ParameterLayerIndex,
				MI->Parent ? *MI->Parent->GetName() : TEXT("None"));
		}

		MI->SetTextureParameterValueEditorOnly(ParamInfo, Layer);
		++BoundCount;
	}

	MI->PostEditChange();
	MI->MarkPackageDirty();

	UE_LOG(LogNTC, Display, TEXT("Mode=PlanA Asset=%s API=Editor Phase=CreateVTMaterial parent=%s bound_slots=%d created=%d"),
		*MI->GetPathName(),
		MI->Parent ? *MI->Parent->GetName() : TEXT("None"),
		BoundCount,
		bCreated ? 1 : 0);
	return MI;
}
