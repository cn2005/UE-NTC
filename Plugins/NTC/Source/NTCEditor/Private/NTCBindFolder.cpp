#include "NTCBindFolder.h"

#include "NTCCompressJob.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ContentBrowserMenuContexts.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "ToolMenus.h"

#define LOCTEXT_NAMESPACE "NTCBindFolder"

namespace
{

struct FNTCBoundSlot
{
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;
	UTexture2D* Texture = nullptr;
	FName ParameterName;
	EMaterialParameterAssociation Association = GlobalParameter;
	int32 LayerIndex = INDEX_NONE;
};

FString CombinationKey(const TArray<FNTCBoundSlot>& Slots)
{
	TArray<FNTCBoundSlot> Sorted = Slots;
	Sorted.Sort([](const FNTCBoundSlot& A, const FNTCBoundSlot& B)
	{
		if (A.Semantic != B.Semantic)
		{
			return A.Semantic < B.Semantic;
		}
		return A.Texture->GetPathName() < B.Texture->GetPathName();
	});
	FString Key;
	for (const FNTCBoundSlot& Slot : Sorted)
	{
		Key += FString::Printf(TEXT("%d:%s;"), static_cast<int32>(Slot.Semantic), *Slot.Texture->GetPathName());
	}
	return Key;
}

FString CombinationKey(const UNTCTextureSet& TextureSet)
{
	TArray<FNTCBoundSlot> Slots;
	for (const FNTCChannelSlot& Slot : TextureSet.Channels)
	{
		if (!Slot.Source)
		{
			continue;
		}
		FNTCBoundSlot Bound;
		Bound.Semantic = Slot.Semantic;
		Bound.Texture = Slot.Source;
		Bound.ParameterName = Slot.ParameterName;
		Bound.Association = Slot.ParameterAssociation;
		Bound.LayerIndex = Slot.ParameterLayerIndex;
		Slots.Add(Bound);
	}
	return Slots.Num() > 0 ? CombinationKey(Slots) : FString();
}

bool CollectSlots(UMaterialInterface* Material, TArray<FNTCBoundSlot>& OutSlots, FString& OutError)
{
	OutSlots.Reset();
	TArray<FMaterialParameterInfo> Infos;
	TArray<FGuid> Ids;
	Material->GetAllTextureParameterInfo(Infos, Ids);

	int32 TotalChannels = 0;
	int32 SkippedVT = 0;
	for (const FMaterialParameterInfo& Info : Infos)
	{
		UTexture* Texture = nullptr;
		if (!Material->GetTextureParameterValue(FHashedMaterialParameterInfo(Info), Texture) || !Texture)
		{
			continue;
		}
		UTexture2D* Texture2D = Cast<UTexture2D>(Texture);
		if (!Texture2D)
		{
			continue;
		}
		if (Texture2D->VirtualTextureStreaming)
		{
			++SkippedVT;
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped Virtual Texture parameter %s (%s)"),
				*Material->GetName(), *Info.Name.ToString(), *Texture2D->GetName());
			continue;
		}
		if (Texture2D->Source.GetNumMips() <= 0 || Texture2D->Source.GetSizeX() <= 0)
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped non-CPU-readable texture %s (%s)"),
				*Material->GetName(), *Info.Name.ToString(), *Texture2D->GetName());
			continue;
		}

		const ENTCChannelSemantic Semantic = NTCInferSemanticFromTexture(Texture2D, Info.Name.ToString());
		const int32 SlotChannels = NTCChannelCount(Semantic, false);
		if (TotalChannels + SlotChannels > 16)
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped parameter %s: exceeds 16-channel NTC budget (%d + %d)"),
				*Material->GetName(), *Info.Name.ToString(), TotalChannels, SlotChannels);
			continue;
		}
		TotalChannels += SlotChannels;

		FNTCBoundSlot Slot;
		Slot.Semantic = Semantic;
		Slot.Texture = Texture2D;
		Slot.ParameterName = Info.Name;
		Slot.Association = Info.Association;
		Slot.LayerIndex = Info.Index;
		OutSlots.Add(Slot);
	}
	if (OutSlots.Num() == 0)
	{
		OutError = SkippedVT > 0
			? TEXT("all texture parameters use Virtual Texture Streaming (not supported by v1 On-Load)")
			: TEXT("no compressible UTexture2D parameters found");
		return false;
	}
	OutError.Reset();
	return true;
}

template <typename T>
void LoadAssets(IAssetRegistry& Registry, UClass* Class, TArray<T*>& OutAssets)
{
	FARFilter Filter;
	Filter.ClassPaths.Add(Class->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> Assets;
	Registry.GetAssets(Filter, Assets);
	for (const FAssetData& Asset : Assets)
	{
		if (T* Object = Cast<T>(Asset.GetAsset()))
		{
			OutAssets.Add(Object);
		}
	}
}

UObject* CreateAsset(const FString& Folder, const FString& PreferredName, UClass* Class)
{
	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get();
	FString PackageName;
	FString AssetName;
	AssetTools.CreateUniqueAssetName(Folder / PreferredName, TEXT(""), PackageName, AssetName);
	UPackage* Package = CreatePackage(*PackageName);
	UObject* Object = NewObject<UObject>(Package, Class, *AssetName, RF_Public | RF_Standalone | RF_Transactional);
	FAssetRegistryModule::AssetCreated(Object);
	Package->MarkPackageDirty();
	return Object;
}

UMaterialInterface* ResolveStrippedParentMaterial(UMaterialInterface* Material, const TArray<FNTCBoundSlot>& Slots, const FString& DestFolder)
{
	UMaterialInstanceConstant* SourceMIC = Cast<UMaterialInstanceConstant>(Material);
	if (!SourceMIC)
	{
		return Material;
	}
	UMaterial* BaseMaterial = SourceMIC->GetMaterial();
	if (!BaseMaterial)
	{
		return Material;
	}

	// 检查原 MIC（含其父 MI 链）是否存在需要保留的非纹理覆盖（标量、向量、静态开关、基础属性或非 NTC 纹理）。
	const FString StrippedName = FString::Printf(TEXT("%s_NTC"), *SourceMIC->GetName());
	UMaterialInstanceConstant* StrippedMI = Cast<UMaterialInstanceConstant>(CreateAsset(DestFolder, StrippedName, UMaterialInstanceConstant::StaticClass()));
	if (!StrippedMI)
	{
		return BaseMaterial;
	}
	StrippedMI->SetParentEditorOnly(BaseMaterial, false);
	StrippedMI->CopyMaterialUniformParametersEditorOnly(SourceMIC, /*bIncludeStaticParams=*/true);
	StrippedMI->BasePropertyOverrides = SourceMIC->BasePropertyOverrides;

	// 仅剥离已被 NTC 接管的纹理覆盖（断开对源贴图的硬引用），保留所有标量、向量、静态开关与未进 NTC 的辅助贴图。
	StrippedMI->TextureParameterValues.RemoveAll([&Slots](const FTextureParameterValue& Value)
	{
		for (const FNTCBoundSlot& Slot : Slots)
		{
			if (Value.ParameterInfo.Name == Slot.ParameterName
				&& Value.ParameterInfo.Association == Slot.Association
				&& Value.ParameterInfo.Index == Slot.LayerIndex)
			{
				return true;
			}
		}
		return false;
	});

	StrippedMI->PostEditChange();
	StrippedMI->MarkPackageDirty();
	return StrippedMI;
}

void BindFolderInternal(const FString& Folder, const bool bShowDialog, const bool bAutoQueueCompress)
{
	FString Path = Folder;
	Path.RemoveFromEnd(TEXT("/"));
	if (!FPackageName::IsValidLongPackageName(Path))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind invalid folder"), *Folder);
		return;
	}

	FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
	IAssetRegistry& Registry = AssetRegistryModule.Get();

	FARFilter Filter;
	Filter.PackagePaths.Add(FName(*Path));
	Filter.bRecursivePaths = true;
	Filter.ClassPaths.Add(UMaterial::StaticClass()->GetClassPathName());
	Filter.ClassPaths.Add(UMaterialInstanceConstant::StaticClass()->GetClassPathName());
	Filter.bRecursiveClasses = true;
	TArray<FAssetData> MaterialAssets;
	Registry.GetAssets(Filter, MaterialAssets);

	TArray<UNTCTextureSet*> ExistingSets;
	LoadAssets(Registry, UNTCTextureSet::StaticClass(), ExistingSets);
	TMap<FString, UNTCTextureSet*> SetsByKey;
	for (UNTCTextureSet* TextureSet : ExistingSets)
	{
		const FString Key = CombinationKey(*TextureSet);
		if (Key.IsEmpty())
		{
			continue;
		}
		if (UNTCTextureSet** Found = SetsByKey.Find(Key))
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind duplicate texture set %s, keeping %s"), *TextureSet->GetName(), *Key, *(*Found)->GetName());
			continue;
		}
		SetsByKey.Add(Key, TextureSet);
	}

	TArray<UNTCMaterialBinding*> ExistingBindings;
	LoadAssets(Registry, UNTCMaterialBinding::StaticClass(), ExistingBindings);
	TMap<FSoftObjectPath, UNTCMaterialBinding*> BindingByMaterial;
	for (UNTCMaterialBinding* Binding : ExistingBindings)
	{
		const FSoftObjectPath Key = !Binding->SourceMaterial.IsNull()
			? Binding->SourceMaterial.ToSoftObjectPath()
			: FSoftObjectPath(Binding->ParentMaterial);
		if (Key.IsValid() && !BindingByMaterial.Contains(Key))
		{
			BindingByMaterial.Add(Key, Binding);
		}
	}

	int32 CreatedSets = 0;
	int32 ReusedMaterials = 0;
	int32 CreatedBindings = 0;
	int32 Skipped = 0;
	TSet<UNTCTextureSet*> QueuedSets;
	const FString DestFolder = Path / TEXT("NTC");

	for (const FAssetData& Asset : MaterialAssets)
	{
		// 跳过输出目录 NTC/ 内已经生成的剥离版中间 MI_*_NTC，保证重复执行幂等。
		if (Asset.PackagePath.ToString().StartsWith(DestFolder))
		{
			continue;
		}
		UMaterialInterface* Material = Cast<UMaterialInterface>(Asset.GetAsset());
		if (!Material)
		{
			continue;
		}
		TArray<FNTCBoundSlot> Slots;
		FString Error;
		if (!CollectSlots(Material, Slots, Error))
		{
			++Skipped;
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped: %s"), *Material->GetPathName(), *Error);
			continue;
		}

		const FString Key = CombinationKey(Slots);
		UNTCTextureSet* TextureSet = nullptr;
		if (UNTCTextureSet** Found = SetsByKey.Find(Key))
		{
			TextureSet = *Found;
			++ReusedMaterials;
		}
		else
		{
			const FString PreferredName = FString::Printf(TEXT("TS_%s"), *Slots[0].Texture->GetName());
			TextureSet = Cast<UNTCTextureSet>(CreateAsset(DestFolder, PreferredName, UNTCTextureSet::StaticClass()));
			if (!TextureSet)
			{
				++Skipped;
				UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind failed to create texture set"), *Material->GetPathName());
				continue;
			}
			TextureSet->Channels.Reset();
			for (const FNTCBoundSlot& Slot : Slots)
			{
				FNTCChannelSlot Channel;
				Channel.Semantic = Slot.Semantic;
				Channel.ParameterName = Slot.ParameterName;
				Channel.ParameterAssociation = Slot.Association;
				Channel.ParameterLayerIndex = Slot.LayerIndex;
				Channel.Source = Slot.Texture;
				TextureSet->Channels.Add(Channel);
			}
			TextureSet->MarkPackageDirty();
			SetsByKey.Add(Key, TextureSet);
			++CreatedSets;
		}

		if (bAutoQueueCompress && TextureSet->GetPayloadSize() <= 0 && !QueuedSets.Contains(TextureSet))
		{
			QueuedSets.Add(TextureSet);
			NTCEditor_EnqueueCompress(TextureSet);
		}

		const FSoftObjectPath MaterialPath(Material);
		if (UNTCMaterialBinding** Existing = BindingByMaterial.Find(MaterialPath))
		{
			if ((*Existing)->TextureSet != TextureSet)
			{
				const FString OtherName = (*Existing)->TextureSet ? (*Existing)->TextureSet->GetName() : TEXT("None");
				UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind already bound to %s"), *Material->GetName(), *OtherName);
			}
			continue;
		}

		const FString BindingName = FString::Printf(TEXT("NB_%s"), *Material->GetName());
		UNTCMaterialBinding* Binding = Cast<UNTCMaterialBinding>(CreateAsset(DestFolder, BindingName, UNTCMaterialBinding::StaticClass()));
		if (!Binding)
		{
			++Skipped;
			UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind failed to create binding"), *Material->GetPathName());
			continue;
		}
		Binding->Mode = ENTCInferenceMode::OnLoad;
		// 为 MIC 生成剥离版中间 MI_*_NTC：断开对源贴图的硬引用（保证 Cook 剥离 0 报错），
		// 同时完整保留原 MI 的标量、向量、静态开关与基础属性覆盖（如 Megascans 的 UV Tiling / Tint / Roughness 乘数）。
		Binding->ParentMaterial = ResolveStrippedParentMaterial(Material, Slots, DestFolder);
		Binding->SourceMaterial = Material;
		Binding->TextureSet = TextureSet;
		for (int32 SlotIdx = 0; SlotIdx < Slots.Num(); ++SlotIdx)
		{
			const FNTCBoundSlot& Slot = Slots[SlotIdx];
			const bool bMatchesSlot = TextureSet->Channels.IsValidIndex(SlotIdx)
				&& TextureSet->Channels[SlotIdx].ParameterName == Slot.ParameterName
				&& TextureSet->Channels[SlotIdx].ParameterAssociation == Slot.Association
				&& TextureSet->Channels[SlotIdx].ParameterLayerIndex == Slot.LayerIndex;
			if (bMatchesSlot)
			{
				continue;
			}
			FNTCParameterRemap Remap;
			Remap.Semantic = Slot.Semantic;
			Remap.SlotIndex = SlotIdx;
			Remap.ParameterName = Slot.ParameterName;
			Remap.ParameterAssociation = Slot.Association;
			Remap.ParameterLayerIndex = Slot.LayerIndex;
			Binding->ParameterRemap.Add(Remap);
		}
		Binding->MarkPackageDirty();
		BindingByMaterial.Add(MaterialPath, Binding);
		++CreatedBindings;
	}

	const FString Summary = FString::Printf(
		TEXT("文件夹 %s\n材质 %d\n新建贴图集 %d\n沿用已有贴图集的材质 %d\n新建绑定 %d\n跳过 %d\n排队训练 %d\n\n资产在 %s，尚未保存。"),
		*Path, MaterialAssets.Num(), CreatedSets, ReusedMaterials, CreatedBindings, Skipped, QueuedSets.Num(), *DestFolder);
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind materials=%d sets=%d reused=%d bindings=%d skipped=%d queued=%d"),
		*Path, MaterialAssets.Num(), CreatedSets, ReusedMaterials, CreatedBindings, Skipped, QueuedSets.Num());
	if (bShowDialog)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Summary));
	}
}

void ExecuteBindFolder(const FToolMenuContext& Context)
{
	const UContentBrowserFolderContext* FolderContext = Context.FindContext<UContentBrowserFolderContext>();
	if (!FolderContext || FolderContext->SelectedPackagePaths.Num() == 0)
	{
		return;
	}
	if (!FolderContext->bCanBeModified)
	{
		FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("ReadOnly", "这个文件夹不能写入。请选内容目录里的文件夹。"));
		return;
	}
	for (const FString& Path : FolderContext->SelectedPackagePaths)
	{
		BindFolderInternal(Path, true, true);
	}
}

void RegisterFolderMenu()
{
	FToolMenuOwnerScoped OwnerScoped(FToolMenuOwner(TEXT("NTCEditor")));
	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("ContentBrowser.FolderContextMenu");
	FToolMenuSection& Section = Menu->FindOrAddSection("NTC");
	Section.AddMenuEntry(
		"NTCBindFolder",
		LOCTEXT("BindFolder", "为文件夹建立 NTC 绑定"),
		LOCTEXT("BindFolderTip", "包含子文件夹。认 BaseColor、Normal、Roughness、Metallic、AO、Emissive。同一组贴图只建一份贴图集，并排队训练。不改原材质。"),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&ExecuteBindFolder));
}

FDelegateHandle GMenuStartupHandle;

} // namespace

void NTCEditor_BindFolder(const FString& Folder, const bool bShowDialog, const bool bAutoQueueCompress)
{
	BindFolderInternal(Folder, bShowDialog, bAutoQueueCompress);
}

void NTCEditor_RegisterFolderMenu()
{
	GMenuStartupHandle = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateStatic(&RegisterFolderMenu));
}

void NTCEditor_UnregisterFolderMenu()
{
	if (GMenuStartupHandle.IsValid())
	{
		UToolMenus::UnRegisterStartupCallback(GMenuStartupHandle);
		GMenuStartupHandle.Reset();
	}
	UToolMenus::UnregisterOwner(FToolMenuOwner(TEXT("NTCEditor")));
}

#undef LOCTEXT_NAMESPACE
