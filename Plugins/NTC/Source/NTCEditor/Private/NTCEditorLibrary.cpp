#include "NTCEditorLibrary.h"

#include "NTCBindFolder.h"
#include "NTCCompressJob.h"
#include "NTCDeveloperSettings.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"
#include "NTCVTBatchPlanner.h"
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
	const bool bWrapBorder,
	const bool bBindFallbackSourceVT)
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
		// 默认不绑定 FallbackSourceVT，避免 Shipping Cook 经硬引用将源 VT 贴图打入 .pak；仅在显式开启 PA5 对照回退时填充。
		Layer->FallbackSourceVT = (bBindFallbackSourceVT && Slot.Source && Slot.Source->VirtualTextureStreaming)
			? Slot.Source.Get()
			: nullptr;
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
	const bool bWrapBorder,
	const bool bBindFallbackSourceVT)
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
		TextureSet, DestFolder, TileSize, TileBorderSize, bWrapBorder, bBindFallbackSourceVT);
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

FNTCPlanAVTBatchReport UNTCEditorLibrary::ConvertFolderToPlanAVT(
	const FString& FolderPath,
	const FString& OutputFolder,
	const bool bDryRun,
	const bool bAutoCompressSync,
	const bool bBindFallbackSourceVT,
	const int32 TileSize,
	const int32 TileBorderSize,
	const bool bWrapBorder,
	const int32 MinTextureDimension,
	const int32 MinChannelsPerSet)
{
	FNTCPlanAVTBatchReport Report;
	Report.FolderPath = FolderPath;
	Report.bDryRun = bDryRun;

	FString CleanFolder = FolderPath;
	CleanFolder.RemoveFromEnd(TEXT("/"));
	if (CleanFolder.IsEmpty() || !FPackageName::IsValidLongPackageName(CleanFolder))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=None API=Editor Phase=BatchConvert invalid FolderPath '%s'"), *FolderPath);
		return Report;
	}

	FString DestFolder = OutputFolder;
	DestFolder.RemoveFromEnd(TEXT("/"));
	if (DestFolder.IsEmpty() || !FPackageName::IsValidLongPackageName(DestFolder))
	{
		DestFolder = CleanFolder / TEXT("NTC_VT");
	}
	Report.OutputFolder = DestFolder;

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.PackagePaths.Add(FName(*CleanFolder));
	Filter.bRecursivePaths = true;
	Filter.ClassPaths.Add(UMaterialInstanceConstant::StaticClass()->GetClassPathName());
	TArray<FAssetData> MaterialAssets;
	Registry.GetAssets(Filter, MaterialAssets);

	TMap<FString, UMaterialInstanceConstant*> LoadedMaterials;
	TMap<FString, UTexture2D*> LoadedTextures;
	TArray<FNTCVTMaterialSlotCandidate> Candidates;

	for (const FAssetData& Asset : MaterialAssets)
	{
		UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(Asset.GetAsset());
		if (!MI)
		{
			continue;
		}
		++Report.ScannedMaterials;
		const FString MatPath = MI->GetPathName();
		LoadedMaterials.Add(MatPath, MI);

		TArray<FMaterialParameterInfo> Infos;
		TArray<FGuid> Ids;
		MI->GetAllTextureParameterInfo(Infos, Ids);

		for (const FMaterialParameterInfo& Info : Infos)
		{
			UTexture* Tex = nullptr;
			if (!MI->GetTextureParameterValue(FHashedMaterialParameterInfo(Info), Tex) || !Tex)
			{
				continue;
			}
			if (Cast<UNTCVirtualTextureLayer>(Tex))
			{
				++Report.AlreadyBoundVTSlots;
				continue;
			}
			UTexture2D* Tex2D = Cast<UTexture2D>(Tex);
			if (!Tex2D || !Tex2D->VirtualTextureStreaming)
			{
				continue;
			}
			// 继承 v1 教训：严禁把 /Engine/ 内置占位图卷入压缩或替换。
			if (!Tex2D->GetOutermost()->GetName().StartsWith(TEXT("/Game/")))
			{
				continue;
			}
			const int32 SrcW = Tex2D->Source.GetSizeX();
			const int32 SrcH = Tex2D->Source.GetSizeY();
			if (Tex2D->Source.GetNumMips() <= 0 || SrcW <= 0 || SrcH <= 0)
			{
				continue;
			}

			const ENTCChannelSemantic Semantic = NTCInferSemanticFromTexture(Tex2D, Info.Name.ToString());
			const int32 ChannelCount = NTCChannelCount(Semantic, /*bHasAlpha=*/false);
			const FString TexPath = Tex2D->GetPathName();
			LoadedTextures.Add(TexPath, Tex2D);

			FNTCVTMaterialSlotCandidate Cand;
			Cand.MaterialPath = MatPath;
			Cand.ParameterName = Info.Name;
			Cand.Association = Info.Association;
			Cand.LayerIndex = Info.Index;
			Cand.Semantic = Semantic;
			Cand.ChannelCount = ChannelCount;
			Cand.TexturePath = TexPath;
			Cand.Width = SrcW;
			Cand.Height = SrcH;
			Candidates.Add(MoveTemp(Cand));
		}
	}

	FNTCVTBatchPlanConfig Config;
	Config.MaxChannelsPerSet = 16;
	Config.MaxSlotsPerSet = FNTCVTLayerLayout::MaxLayersPerProducer;
	Config.MinChannelsPerSet = FMath::Max(1, MinChannelsPerSet);
	Config.MinTextureDimension = FMath::Max(1, MinTextureDimension);

	const FNTCVTBatchPlanResult Plan = FNTCVTBatchPlanner::BuildPlan(Candidates, Config);
	Report.EligibleMaterials = Plan.EligibleMaterials;
	Report.MatchedVTSlots = Plan.MatchedSlots;
	Report.UniqueVTSourceTextures = Plan.UniqueSourceTextures;
	Report.PlannedTextureSets = Plan.PlannedSets.Num();
	Report.SplitChunks = Plan.SplitChunks;
	Report.SkippedSmallSlots = Plan.SkippedSmallSlots;
	Report.SkippedLowBenefitChunks = Plan.SkippedLowBenefitChunks;

	if (bDryRun)
	{
		UE_LOG(LogNTC, Display,
			TEXT("Mode=PlanA Phase=BatchConvertDryRun Folder=%s Output=%s ScannedMI=%d EligibleMI=%d MatchedSlots=%d AlreadyBound=%d UniqueVTTex=%d PlannedSets=%d SplitChunks=%d SkippedSmall=%d SkippedLowBenefit=%d"),
			*CleanFolder,
			*DestFolder,
			Report.ScannedMaterials,
			Report.EligibleMaterials,
			Report.MatchedVTSlots,
			Report.AlreadyBoundVTSlots,
			Report.UniqueVTSourceTextures,
			Report.PlannedTextureSets,
			Report.SplitChunks,
			Report.SkippedSmallSlots,
			Report.SkippedLowBenefitChunks);
		return Report;
	}

	float DefaultBpp = 5.0f;
	if (const UNTCDeveloperSettings* Settings = GetDefault<UNTCDeveloperSettings>())
	{
		DefaultBpp = Settings->DefaultBitsPerPixel;
	}

	TArray<TArray<UNTCVirtualTextureLayer*>> LayersPerSet;
	LayersPerSet.SetNum(Plan.PlannedSets.Num());

	for (int32 SetIdx = 0; SetIdx < Plan.PlannedSets.Num(); ++SetIdx)
	{
		const FNTCVTPlannedSet& PlannedSet = Plan.PlannedSets[SetIdx];
		const FString SetAssetName = SanitizeAssetToken(PlannedSet.SuggestedName);

		bool bCreated = false;
		UNTCTextureSet* TextureSet = FindOrCreatePackageAsset<UNTCTextureSet>(DestFolder, SetAssetName, bCreated);
		if (!TextureSet)
		{
			UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Phase=BatchConvert failed to create TextureSet %s/%s"), *DestFolder, *SetAssetName);
			continue;
		}

		TextureSet->Modify();
		if (bCreated)
		{
			TextureSet->BitsPerPixel = DefaultBpp;
		}
		TextureSet->Channels.Reset();
		TextureSet->Channels.Reserve(PlannedSet.Slots.Num());
		for (const FNTCVTPlannedSetSlot& PlannedSlot : PlannedSet.Slots)
		{
			FNTCChannelSlot Slot;
			Slot.Semantic = PlannedSlot.Semantic;
			Slot.ParameterName = PlannedSlot.PreferredParameterName;
			Slot.ParameterAssociation = PlannedSlot.PreferredAssociation;
			Slot.ParameterLayerIndex = PlannedSlot.PreferredLayerIndex;
#if WITH_EDITORONLY_DATA
			Slot.Source = LoadedTextures.FindRef(PlannedSlot.TexturePath);
#endif
			TextureSet->Channels.Add(MoveTemp(Slot));
		}
		TextureSet->MarkPackageDirty();
		++Report.CreatedOrUpdatedSets;

		if (bAutoCompressSync)
		{
			if (TextureSet->GetPayloadSize() > 0)
			{
				++Report.CompressedSets;
			}
			else
			{
				FString CompressError;
				if (CompressTextureSetSync(TextureSet, CompressError))
				{
					++Report.CompressedSets;
				}
				else
				{
					++Report.FailedCompressSets;
					UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=%s Phase=BatchCompress failed: %s"),
						*TextureSet->GetName(), *CompressError);
				}
			}
		}

		LayersPerSet[SetIdx] = CreateVirtualTextureLayersForSet(
			TextureSet, DestFolder, TileSize, TileBorderSize, bWrapBorder, bBindFallbackSourceVT);
		Report.CreatedOrUpdatedLayers += LayersPerSet[SetIdx].Num();
	}

	// 按材质分组原位替换 VT 槽位，避免对同一 MI 重复触发多次 PostEditChange。
	TMap<FString, TArray<const FNTCVTPlannedMaterialOverride*>> OverridesByMaterial;
	for (const FNTCVTPlannedMaterialOverride& Ov : Plan.MaterialOverrides)
	{
		OverridesByMaterial.FindOrAdd(Ov.MaterialPath).Add(&Ov);
	}

	for (const TPair<FString, TArray<const FNTCVTPlannedMaterialOverride*>>& Pair : OverridesByMaterial)
	{
		UMaterialInstanceConstant* MI = LoadedMaterials.FindRef(Pair.Key);
		if (!MI)
		{
			continue;
		}
		bool bModified = false;
		for (const FNTCVTPlannedMaterialOverride* Ov : Pair.Value)
		{
			if (!LayersPerSet.IsValidIndex(Ov->PlannedSetIndex) || !LayersPerSet[Ov->PlannedSetIndex].IsValidIndex(Ov->SlotIndex))
			{
				continue;
			}
			UNTCVirtualTextureLayer* Layer = LayersPerSet[Ov->PlannedSetIndex][Ov->SlotIndex];
			if (!Layer)
			{
				continue;
			}
			if (!bModified)
			{
				MI->Modify();
				bModified = true;
			}
			const FMaterialParameterInfo ParamInfo(Ov->ParameterName, Ov->Association, Ov->LayerIndex);
			MI->SetTextureParameterValueEditorOnly(ParamInfo, Layer);
			++Report.ReplacedMaterialSlots;
		}
		if (bModified)
		{
			MI->PostEditChange();
			MI->MarkPackageDirty();
		}
	}

	UE_LOG(LogNTC, Display,
		TEXT("Mode=PlanA Phase=BatchConvertDone Folder=%s Output=%s EligibleMI=%d Sets=%d Compressed=%d FailedCompress=%d Layers=%d ReplacedSlots=%d FallbackBound=%d"),
		*CleanFolder,
		*DestFolder,
		Report.EligibleMaterials,
		Report.CreatedOrUpdatedSets,
		Report.CompressedSets,
		Report.FailedCompressSets,
		Report.CreatedOrUpdatedLayers,
		Report.ReplacedMaterialSlots,
		bBindFallbackSourceVT ? 1 : 0);
	return Report;
}

int32 UNTCEditorLibrary::RestorePlanAVTMaterialsInFolder(const FString& FolderPath)
{
	FString CleanFolder = FolderPath;
	CleanFolder.RemoveFromEnd(TEXT("/"));
	if (CleanFolder.IsEmpty() || !FPackageName::IsValidLongPackageName(CleanFolder))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=PlanA Asset=None API=Editor Phase=RestoreVTMaterials invalid FolderPath '%s'"), *FolderPath);
		return 0;
	}

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.PackagePaths.Add(FName(*CleanFolder));
	Filter.bRecursivePaths = true;
	Filter.ClassPaths.Add(UMaterialInstanceConstant::StaticClass()->GetClassPathName());
	TArray<FAssetData> MaterialAssets;
	Registry.GetAssets(Filter, MaterialAssets);

	int32 RestoredMaterials = 0;
	int32 RestoredSlots = 0;

	for (const FAssetData& Asset : MaterialAssets)
	{
		UMaterialInstanceConstant* MI = Cast<UMaterialInstanceConstant>(Asset.GetAsset());
		if (!MI)
		{
			continue;
		}

		TArray<TPair<FMaterialParameterInfo, UTexture2D*>> PendingRestores;
		for (const FTextureParameterValue& ParamValue : MI->TextureParameterValues)
		{
			const UNTCVirtualTextureLayer* Layer = Cast<UNTCVirtualTextureLayer>(ParamValue.ParameterValue);
			if (!Layer || !Layer->TextureSet)
			{
				continue;
			}
			if (!Layer->TextureSet->Channels.IsValidIndex(Layer->SlotIndex))
			{
				continue;
			}
#if WITH_EDITORONLY_DATA
			if (UTexture2D* SourceTex = Layer->TextureSet->Channels[Layer->SlotIndex].Source.Get())
			{
				PendingRestores.Emplace(ParamValue.ParameterInfo, SourceTex);
			}
#endif
		}

		if (PendingRestores.IsEmpty())
		{
			continue;
		}

		MI->Modify();
		for (const TPair<FMaterialParameterInfo, UTexture2D*>& Pair : PendingRestores)
		{
			MI->SetTextureParameterValueEditorOnly(Pair.Key, Pair.Value);
			++RestoredSlots;
		}
		MI->PostEditChange();
		MI->MarkPackageDirty();
		++RestoredMaterials;
	}

	UE_LOG(LogNTC, Display, TEXT("Mode=PlanA Phase=RestoreVTMaterials Folder=%s RestoredMI=%d RestoredSlots=%d"),
		*CleanFolder, RestoredMaterials, RestoredSlots);
	return RestoredSlots;
}
