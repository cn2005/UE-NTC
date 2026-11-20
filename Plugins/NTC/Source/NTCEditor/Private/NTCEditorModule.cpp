#include "NTCBindFolder.h"
#include "NTCCompressJob.h"
#include "NTCDeveloperSettings.h"
#include "NTCEditorBridge.h"
#include "NTCLog.h"
#include "NTCTextureSet.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Modules/ModuleManager.h"
#include "UObject/ICookInfo.h"

class FNTCEditorModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		NTC_SetCompressHandler([](UNTCTextureSet* TextureSet, const bool bDebounced)
		{
			NTCEditor_Compress(TextureSet, bDebounced);
		});
		NTC_SetCancelHandler([](UNTCTextureSet* TextureSet)
		{
			NTCEditor_Cancel(TextureSet);
		});
		NTCEditor_StartTicker();
		NTCEditor_RegisterFolderMenu();
		CookHandle = UE::Cook::FDelegates::ModifyCook.AddRaw(this, &FNTCEditorModule::OnModifyCook);
		UE_LOG(LogNTC, Display, TEXT("Mode=None Asset=None API=None Phase=Startup NTCEditor"));
	}

	virtual void ShutdownModule() override
	{
		if (CookHandle.IsValid())
		{
			UE::Cook::FDelegates::ModifyCook.Remove(CookHandle);
			CookHandle.Reset();
		}
		NTCEditor_UnregisterFolderMenu();
		NTCEditor_StopTicker();
		NTC_SetCompressHandler(nullptr);
		NTC_SetCancelHandler(nullptr);
	}

private:
	void OnModifyCook(UE::Cook::ICookInfo&, TArray<UE::Cook::FPackageCookRule>& Rules)
	{
		const UNTCDeveloperSettings* Settings = GetDefault<UNTCDeveloperSettings>();
		if (!Settings || !Settings->bStripSourceTexturesWhenCooking)
		{
			return;
		}

		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry"));
		IAssetRegistry& Registry = AssetRegistryModule.Get();
		FARFilter Filter;
		Filter.ClassPaths.Add(UNTCTextureSet::StaticClass()->GetClassPathName());
		Filter.bRecursiveClasses = true;
		TArray<FAssetData> Assets;
		Registry.GetAssets(Filter, Assets);

		for (const FAssetData& Asset : Assets)
		{
			TArray<FName> Referencers;
			Registry.GetReferencers(Asset.PackageName, Referencers);
			Referencers.Remove(Asset.PackageName);
			if (Referencers.Num() == 0)
			{
				continue;
			}
			FString Sources;
			if (!Asset.GetTagValue(FName(TEXT("NTC.SourcePackages")), Sources) || Sources.IsEmpty())
			{
				continue;
			}
			TArray<FString> Packages;
			Sources.ParseIntoArray(Packages, TEXT(","), true);
			for (const FString& PackageName : Packages)
			{
				UE::Cook::FPackageCookRule Rule;
				Rule.PackageName = FName(*PackageName);
				Rule.CookRule = UE::Cook::EPackageCookRule::NeverCook;
				Rule.InstigatorName = TEXT("NTC");
				Rules.Add(Rule);
				UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=Cook NeverCook %s"), *Asset.AssetName.ToString(), *PackageName);
			}
		}
	}

	FDelegateHandle CookHandle;
};

IMPLEMENT_MODULE(FNTCEditorModule, NTCEditor)
