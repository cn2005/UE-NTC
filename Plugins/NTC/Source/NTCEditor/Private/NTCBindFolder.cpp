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
};

FString CombinationKey(const TArray<FNTCBoundSlot>& Slots)
{
	TArray<FNTCBoundSlot> Sorted = Slots;
	Sorted.Sort([](const FNTCBoundSlot& A, const FNTCBoundSlot& B)
	{
		return A.Semantic < B.Semantic;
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
	TSet<ENTCChannelSemantic> Seen;
	for (const FMaterialParameterInfo& Info : Infos)
	{
		ENTCChannelSemantic Semantic;
		if (!NTCTryParseSemantic(Info.Name.ToString(), Semantic))
		{
			continue;
		}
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
		if (Seen.Contains(Semantic))
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped extra %s parameter %s"), *Material->GetName(), NTCCanonicalSemanticKey(Semantic), *Info.Name.ToString());
			continue;
		}
		Seen.Add(Semantic);
		FNTCBoundSlot Slot;
		Slot.Semantic = Semantic;
		Slot.Texture = Texture2D;
		Slot.ParameterName = Info.Name;
		OutSlots.Add(Slot);
	}
	if (OutSlots.Num() == 0)
	{
		OutError = TEXT("no BaseColor/Normal/Roughness/Metallic/AO/Emissive textures");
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

void BindFolder(const FString& Folder)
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
	TMap<UMaterialInterface*, UNTCMaterialBinding*> BindingByMaterial;
	for (UNTCMaterialBinding* Binding : ExistingBindings)
	{
		if (Binding->ParentMaterial && !BindingByMaterial.Contains(Binding->ParentMaterial))
		{
			BindingByMaterial.Add(Binding->ParentMaterial, Binding);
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
				Channel.ParameterName = NTCDefaultParameterName(Slot.Semantic);
				Channel.Source = Slot.Texture;
				TextureSet->Channels.Add(Channel);
			}
			TextureSet->MarkPackageDirty();
			SetsByKey.Add(Key, TextureSet);
			++CreatedSets;
		}

		if (TextureSet->GetPayloadSize() <= 0 && !QueuedSets.Contains(TextureSet))
		{
			QueuedSets.Add(TextureSet);
			NTCEditor_EnqueueCompress(TextureSet);
		}

		if (UNTCMaterialBinding** Existing = BindingByMaterial.Find(Material))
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
		// 方案 1（Master + MI）：MI 的贴图覆盖硬引用了源贴图，开启 bStripSourceTexturesWhenCooking 时
		// 若 ParentMaterial 直接指向 MI 会触发 Cooker 缺失报错。这里对 MIC 优先向上取 Master Material。
		// 失效条件：若原 MI 还承载了必须保留的标量/静态开关覆盖，需另建不含源贴图覆盖的中间 MI。
		UMaterialInterface* ResolvedParent = Material;
		if (UMaterialInstanceConstant* MIC = Cast<UMaterialInstanceConstant>(Material))
		{
			if (UMaterial* BaseMaterial = MIC->GetMaterial())
			{
				ResolvedParent = BaseMaterial;
			}
		}
		Binding->ParentMaterial = ResolvedParent;
		Binding->TextureSet = TextureSet;
		for (const FNTCBoundSlot& Slot : Slots)
		{
			if (Slot.ParameterName == NTCDefaultParameterName(Slot.Semantic))
			{
				continue;
			}
			FNTCParameterRemap Remap;
			Remap.Semantic = Slot.Semantic;
			Remap.ParameterName = Slot.ParameterName;
			Binding->ParameterRemap.Add(Remap);
		}
		Binding->MarkPackageDirty();
		BindingByMaterial.Add(Material, Binding);
		++CreatedBindings;
	}

	const FString Summary = FString::Printf(
		TEXT("文件夹 %s\n材质 %d\n新建贴图集 %d\n沿用已有贴图集的材质 %d\n新建绑定 %d\n跳过 %d\n排队训练 %d\n\n资产在 %s，尚未保存。"),
		*Path, MaterialAssets.Num(), CreatedSets, ReusedMaterials, CreatedBindings, Skipped, QueuedSets.Num(), *DestFolder);
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind materials=%d sets=%d reused=%d bindings=%d skipped=%d queued=%d"),
		*Path, MaterialAssets.Num(), CreatedSets, ReusedMaterials, CreatedBindings, Skipped, QueuedSets.Num());
	FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Summary));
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
		BindFolder(Path);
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
