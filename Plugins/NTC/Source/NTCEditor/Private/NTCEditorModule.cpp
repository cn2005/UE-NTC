#include "NTCBindFolder.h"
#include "NTCCompressJob.h"
#include "NTCDeveloperSettings.h"
#include "NTCEditorBridge.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"
#include "NTCTextureSet.h"
#include "NTCVirtualTextureLayer.h"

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

		// 收集所有 NTC 贴图集与已被 NTC 绑定替代的原材质包名，用于在剥离前保护共享贴图。
		FARFilter SetFilter;
		SetFilter.ClassPaths.Add(UNTCTextureSet::StaticClass()->GetClassPathName());
		SetFilter.bRecursiveClasses = true;
		TArray<FAssetData> TextureSetAssets;
		Registry.GetAssets(SetFilter, TextureSetAssets);

		TSet<FName> AllowedReferencers;
		for (const FAssetData& Asset : TextureSetAssets)
		{
			AllowedReferencers.Add(Asset.PackageName);
		}

		// 方案 A：将所有 UNTCVirtualTextureLayer 代理包加入白名单，确保其与 TextureSet 同享源图剥离规则。
		FARFilter VTLayerFilter;
		VTLayerFilter.ClassPaths.Add(UNTCVirtualTextureLayer::StaticClass()->GetClassPathName());
		VTLayerFilter.bRecursiveClasses = true;
		TArray<FAssetData> VTLayerAssets;
		Registry.GetAssets(VTLayerFilter, VTLayerAssets);
		for (const FAssetData& LayerAsset : VTLayerAssets)
		{
			AllowedReferencers.Add(LayerAsset.PackageName);
		}

		FARFilter BindingFilter;
		BindingFilter.ClassPaths.Add(UNTCMaterialBinding::StaticClass()->GetClassPathName());
		BindingFilter.bRecursiveClasses = true;
		TArray<FAssetData> BindingAssets;
		Registry.GetAssets(BindingFilter, BindingAssets);
		for (const FAssetData& BindingAsset : BindingAssets)
		{
			AllowedReferencers.Add(BindingAsset.PackageName);
			FString SourceMatPkg;
			if (BindingAsset.GetTagValue(FName(TEXT("NTC.SourceMaterial")), SourceMatPkg) && !SourceMatPkg.IsEmpty())
			{
				AllowedReferencers.Add(FName(*SourceMatPkg));
			}
			else if (const UNTCMaterialBinding* LoadedBinding = Cast<UNTCMaterialBinding>(BindingAsset.GetAsset()))
			{
				if (!LoadedBinding->SourceMaterial.IsNull())
				{
					const FString LoadedPkg = LoadedBinding->SourceMaterial.ToSoftObjectPath().GetLongPackageName();
					if (!LoadedPkg.IsEmpty())
					{
						AllowedReferencers.Add(FName(*LoadedPkg));
					}
				}
			}
		}

		TSet<FName> MarkedNeverCook;
		for (const FAssetData& Asset : TextureSetAssets)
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
				if (!PackageName.StartsWith(TEXT("/Game/")))
				{
					continue;
				}
				const FName SourcePkgName(*PackageName);
				if (MarkedNeverCook.Contains(SourcePkgName))
				{
					continue;
				}

				// 共享引用保护：若该源贴图还被 NTC 体系之外的资产（未转 NTC 的材质/UI/Decal/主材质默认节点）引用，
				// 则拒绝标 NeverCook，避免破坏无关资产的 Cook。
				TArray<FName> SourceReferencers;
				Registry.GetReferencers(SourcePkgName, SourceReferencers);
				TArray<FString> ConflictingRefs;
				for (const FName RefPkg : SourceReferencers)
				{
					if (RefPkg == SourcePkgName || AllowedReferencers.Contains(RefPkg))
					{
						continue;
					}
					ConflictingRefs.Add(RefPkg.ToString());
				}
				if (ConflictingRefs.Num() > 0)
				{
					UE_LOG(LogNTC, Warning,
						TEXT("Mode=OnLoad Asset=%s API=None Phase=Cook kept shared source texture %s (still referenced by %d non-NTC asset(s), e.g. %s)"),
						*Asset.AssetName.ToString(),
						*PackageName,
						ConflictingRefs.Num(),
						*ConflictingRefs[0]);
					continue;
				}

				MarkedNeverCook.Add(SourcePkgName);
				UE::Cook::FPackageCookRule Rule;
				Rule.PackageName = SourcePkgName;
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
