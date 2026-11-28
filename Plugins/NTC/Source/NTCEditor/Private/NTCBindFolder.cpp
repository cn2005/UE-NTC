#include "NTCBindFolder.h"

#include "NTCCompressJob.h"
#include "NTCDeveloperSettings.h"
#include "NTCEditorLibrary.h"
#include "NTCLog.h"
#include "NTCMaterialBinding.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"
#include "NTCVirtualTextureLayer.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ContentBrowserMenuContexts.h"
#include "Engine/Texture2D.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "Misc/MessageDialog.h"
#include "Misc/PackageName.h"
#include "TextureResource.h"
#include "ToolMenus.h"

#define LOCTEXT_NAMESPACE "NTCBindFolder"

namespace
{

constexpr double kBytesPerMiB = 1024.0 * 1024.0;
constexpr double kMipChainFactor = 4.0 / 3.0;
// 基于 MetalPlates013 实测校准：2K @ 5.0 bpp 理论裸数据 2.50 MiB，实测 .ntc 打包后 2.68 MiB（约 +8% 权重/头开销）。
constexpr double kNtcOverheadFactor = 1.08;

struct FNTCBoundSlot
{
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;
	UTexture2D* Texture = nullptr;
	FName ParameterName;
	EMaterialParameterAssociation Association = GlobalParameter;
	int32 LayerIndex = INDEX_NONE;
	int32 ChannelCount = 0;
};

enum class ECollectSlotResult : uint8
{
	Eligible,
	AllVT,
	OverBudget,
	LowBenefit,
	Other
};

int32 AlignDim4(const int32 Value)
{
	return FMath::Max(4, (Value + 3) & ~3);
}

void GetTextureDimensions(const UTexture2D* Texture, int32& OutWidth, int32& OutHeight)
{
	OutWidth = Texture ? Texture->Source.GetSizeX() : 0;
	OutHeight = Texture ? Texture->Source.GetSizeY() : 0;
	if (OutWidth <= 0 || OutHeight <= 0)
	{
		OutWidth = Texture ? Texture->GetSizeX() : 0;
		OutHeight = Texture ? Texture->GetSizeY() : 0;
	}
}

double EstimateTextureBcnBpp(const UTexture2D* Texture, const ENTCChannelSemantic Semantic)
{
	if (!Texture)
	{
		return 4.0;
	}
	if (const FTexturePlatformData* PlatformData = Texture->GetPlatformData())
	{
		switch (PlatformData->PixelFormat)
		{
		case PF_DXT1:
		case PF_BC4:
			return 4.0;
		case PF_DXT5:
		case PF_BC5:
		case PF_BC6H:
		case PF_BC7:
		case PF_G8:
			return 8.0;
		case PF_B8G8R8A8:
		case PF_A8R8G8B8:
			return 32.0;
		case PF_FloatRGBA:
			return 64.0;
		default:
			break;
		}
	}
	switch (Texture->CompressionSettings)
	{
	case TC_Normalmap:
	case TC_BC7:
	case TC_HDR:
		return 8.0;
	case TC_Grayscale:
	case TC_Alpha:
	case TC_Masks:
		return 4.0;
	default:
		break;
	}
	return (Semantic == ENTCChannelSemantic::Normal || Semantic == ENTCChannelSemantic::LinearRGBA) ? 8.0 : 4.0;
}

struct FNTCPreflightConfig
{
	bool bEnablePreflightGate = true;
	float MinNonVTPixelRatio = 0.50f;
	float MinNetSavingsMB = 20.0f;
	float RuntimeOverheadMB = 6.67f;
	int32 MinChannelsPerSet = 3;
	int32 MinTextureDimension = 512;
	float DefaultBitsPerPixel = 5.0f;
	float EstimatedBcnPackagedRatio = 0.66f;
};

FNTCPreflightConfig LoadPreflightConfig()
{
	FNTCPreflightConfig Config;
	if (const UNTCDeveloperSettings* Settings = GetDefault<UNTCDeveloperSettings>())
	{
		Config.bEnablePreflightGate = Settings->bEnablePreflightGate;
		Config.MinNonVTPixelRatio = Settings->MinNonVTPixelRatio;
		Config.MinNetSavingsMB = Settings->MinNetSavingsMB;
		Config.RuntimeOverheadMB = Settings->RuntimeOverheadMB;
		Config.MinChannelsPerSet = Settings->MinChannelsPerSet;
		Config.MinTextureDimension = Settings->MinTextureDimension;
		Config.DefaultBitsPerPixel = Settings->DefaultBitsPerPixel;
		Config.EstimatedBcnPackagedRatio = Settings->EstimatedBcnPackagedRatio;
	}
	return Config;
}

double EstimateTexturePackagedBcnBytes(const UTexture2D* Texture, const ENTCChannelSemantic Semantic, const FNTCPreflightConfig& Settings)
{
	int32 Width = 0;
	int32 Height = 0;
	GetTextureDimensions(Texture, Width, Height);
	if (Width <= 0 || Height <= 0)
	{
		return 0.0;
	}
	const double Pixels = static_cast<double>(AlignDim4(Width)) * static_cast<double>(AlignDim4(Height));
	const double Bpp = EstimateTextureBcnBpp(Texture, Semantic);
	const double RawBytes = Pixels * kMipChainFactor * (Bpp / 8.0);
	return RawBytes * static_cast<double>(Settings.EstimatedBcnPackagedRatio);
}

double EstimateSetNtcBytes(const TArray<FNTCBoundSlot>& Slots, const FNTCPreflightConfig& Settings)
{
	if (Slots.Num() == 0 || !Slots[0].Texture)
	{
		return 0.0;
	}
	int32 Width = 0;
	int32 Height = 0;
	GetTextureDimensions(Slots[0].Texture, Width, Height);
	if (Width <= 0 || Height <= 0)
	{
		return 0.0;
	}
	const double Pixels = static_cast<double>(AlignDim4(Width)) * static_cast<double>(AlignDim4(Height));
	return Pixels * (static_cast<double>(Settings.DefaultBitsPerPixel) / 8.0) * kNtcOverheadFactor;
}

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

struct FFolderTextureStats
{
	TSet<const UTexture2D*> VTTextures;
	TSet<const UTexture2D*> NonVTTextures;
	TMap<const UTexture2D*, double> EligibleTextureBcnBytes;
};

ECollectSlotResult CollectSlots(
	UMaterialInterface* Material,
	const FNTCPreflightConfig& Settings,
	TArray<FNTCBoundSlot>& OutSlots,
	FFolderTextureStats* OutStats,
	FString& OutReason)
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
		if (!Texture2D->GetOutermost()->GetName().StartsWith(TEXT("/Game/")))
		{
			continue;
		}
		if (Texture2D->VirtualTextureStreaming)
		{
			++SkippedVT;
			if (OutStats)
			{
				OutStats->VTTextures.Add(Texture2D);
			}
			continue;
		}
		if (OutStats)
		{
			OutStats->NonVTTextures.Add(Texture2D);
		}
		if (Texture2D->Source.GetNumMips() <= 0 || Texture2D->Source.GetSizeX() <= 0)
		{
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped non-CPU-readable texture %s (%s)"),
				*Material->GetName(), *Info.Name.ToString(), *Texture2D->GetName());
			continue;
		}

		const ENTCChannelSemantic Semantic = NTCInferSemanticFromTexture(Texture2D, Info.Name.ToString());
		const int32 SlotChannels = NTCChannelCount(Semantic, false);
		TotalChannels += SlotChannels;

		FNTCBoundSlot Slot;
		Slot.Semantic = Semantic;
		Slot.Texture = Texture2D;
		Slot.ParameterName = Info.Name;
		Slot.Association = Info.Association;
		Slot.LayerIndex = Info.Index;
		Slot.ChannelCount = SlotChannels;
		OutSlots.Add(Slot);
	}

	if (OutSlots.Num() == 0)
	{
		if (SkippedVT > 0)
		{
			OutReason = TEXT("all texture parameters use Virtual Texture Streaming (not supported by v1 On-Load)");
			return ECollectSlotResult::AllVT;
		}
		OutReason = TEXT("no compressible /Game/ UTexture2D parameters found");
		return ECollectSlotResult::Other;
	}

	// 超出 LibNTC 16 通道硬上限时整材质拒绝，避免静默丢弃后半部分槽位导致半接管状态。
	if (TotalChannels > 16)
	{
		OutSlots.Reset();
		OutReason = FString::Printf(TEXT("total non-VT channels (%d) exceeds LibNTC 16-channel limit; skipped to avoid partial material override"), TotalChannels);
		return ECollectSlotResult::OverBudget;
	}

	// 反膨胀护栏 1：通道数过少（如单通道 BC4 Mask/Height）在 5 bpp 下通常比原 BC4+Oodle 更大。
	if (TotalChannels < Settings.MinChannelsPerSet)
	{
		OutSlots.Reset();
		OutReason = FString::Printf(TEXT("channel count (%d) below MinChannelsPerSet (%d); skipped to avoid BC4 inflation"),
			TotalChannels, Settings.MinChannelsPerSet);
		return ECollectSlotResult::LowBenefit;
	}

	// 反膨胀护栏 2：主分辨率过小不值得承担额外解包与 PSO 开销。
	int32 MainWidth = 0;
	int32 MainHeight = 0;
	GetTextureDimensions(OutSlots[0].Texture, MainWidth, MainHeight);
	if (FMath::Max(MainWidth, MainHeight) < Settings.MinTextureDimension)
	{
		OutSlots.Reset();
		OutReason = FString::Printf(TEXT("resolution %dx%d below MinTextureDimension (%d)"),
			MainWidth, MainHeight, Settings.MinTextureDimension);
		return ECollectSlotResult::LowBenefit;
	}

	// 反膨胀护栏 3：按单套估算打包体积，若预计 .ntc 不小于传统 BCn+Oodle 则直接跳过。
	TSet<const UTexture2D*> UniqueSetTextures;
	double SetBcnBytes = 0.0;
	for (const FNTCBoundSlot& Slot : OutSlots)
	{
		if (!UniqueSetTextures.Contains(Slot.Texture))
		{
			UniqueSetTextures.Add(Slot.Texture);
			SetBcnBytes += EstimateTexturePackagedBcnBytes(Slot.Texture, Slot.Semantic, Settings);
		}
	}
	const double SetNtcBytes = EstimateSetNtcBytes(OutSlots, Settings);
	if (SetNtcBytes >= SetBcnBytes)
	{
		OutSlots.Reset();
		OutReason = FString::Printf(TEXT("estimated .ntc (%.2f MB) is not smaller than packaged BCn (%.2f MB)"),
			SetNtcBytes / kBytesPerMiB, SetBcnBytes / kBytesPerMiB);
		return ECollectSlotResult::LowBenefit;
	}

	if (OutStats)
	{
		for (const FNTCBoundSlot& Slot : OutSlots)
		{
			if (!OutStats->EligibleTextureBcnBytes.Contains(Slot.Texture))
			{
				OutStats->EligibleTextureBcnBytes.Add(Slot.Texture, EstimateTexturePackagedBcnBytes(Slot.Texture, Slot.Semantic, Settings));
			}
		}
	}

	OutReason.Reset();
	return ECollectSlotResult::Eligible;
}

const TCHAR* VerdictLabel(const ENTCPreflightVerdict Verdict)
{
	switch (Verdict)
	{
	case ENTCPreflightVerdict::Recommended: return TEXT("RECOMMENDED");
	case ENTCPreflightVerdict::Marginal: return TEXT("MARGINAL");
	default: return TEXT("BLOCKED");
	}
}

FString FormatPreflightReport(const FNTCPreflightReport& Report)
{
	return FString::Printf(
		TEXT("NTC On-Load Preflight Report\n")
		TEXT("Folder: %s\n")
		TEXT("Verdict: %s\n")
		TEXT("Reason: %s\n\n")
		TEXT("Textures (deduplicated across materials):\n")
		TEXT("  Non-VT textures: %d (eligible: %d)\n")
		TEXT("  Virtual textures (VT): %d\n")
		TEXT("  Non-VT pixel area ratio: %.1f%%\n\n")
		TEXT("Materials: %d total | %d eligible (%d unique texture sets)\n")
		TEXT("  Skipped (all VT): %d\n")
		TEXT("  Skipped (low benefit / anti-inflation): %d\n")
		TEXT("  Skipped (>16 channels): %d\n")
		TEXT("  Skipped (other): %d\n\n")
		TEXT("Estimated Packaged Size (eligible non-VT sets):\n")
		TEXT("  Standard BCn (est. post-pak): %.2f MB\n")
		TEXT("  NTC payloads (est.): %.2f MB\n")
		TEXT("  libntc.dll fixed overhead: %.2f MB\n")
		TEXT("  Estimated net savings: %+.2f MB (%.1f%%)\n\n")
		TEXT("Note: v1 On-Load reduces package size only (not VRAM) and incurs ~3s cold-start PSO compile on first decode.\n")
		TEXT("Thresholds can be adjusted in Project Settings -> Plugins -> NTC."),
		*Report.FolderPath,
		VerdictLabel(Report.Verdict),
		*Report.VerdictReason,
		Report.NonVTTextureCount,
		Report.EligibleNonVTTextureCount,
		Report.VTTextureCount,
		Report.NonVTPixelRatio * 100.0f,
		Report.TotalMaterials,
		Report.EligibleMaterials,
		Report.EligibleTextureSets,
		Report.SkippedAllVTMaterials,
		Report.SkippedLowBenefitMaterials,
		Report.SkippedOverBudgetMaterials,
		Report.SkippedOtherMaterials,
		Report.EstimatedBcnMB,
		Report.EstimatedNtcMB,
		Report.RuntimeOverheadMB,
		Report.EstimatedNetSavingsMB,
		Report.EstimatedSavingsPercent);
}

FNTCPreflightReport AnalyzeFolderInternal(const FString& Folder, const bool bShowDialog)
{
	FNTCPreflightReport Report;
	FString Path = Folder;
	Path.RemoveFromEnd(TEXT("/"));
	Report.FolderPath = Path;

	const FNTCPreflightConfig Settings = LoadPreflightConfig();
	Report.RuntimeOverheadMB = Settings.RuntimeOverheadMB;

	if (!FPackageName::IsValidLongPackageName(Path))
	{
		Report.Verdict = ENTCPreflightVerdict::Blocked;
		Report.VerdictReason = TEXT("Invalid content folder path.");
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=None Phase=Preflight invalid folder"), *Folder);
		return Report;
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

	const FString DestFolder = Path / TEXT("NTC");
	FFolderTextureStats Stats;
	TMap<FString, double> UniqueSetNtcBytes;

	for (const FAssetData& Asset : MaterialAssets)
	{
		if (Asset.PackagePath.ToString().StartsWith(DestFolder))
		{
			continue;
		}
		UMaterialInterface* Material = Cast<UMaterialInterface>(Asset.GetAsset());
		if (!Material)
		{
			continue;
		}
		++Report.TotalMaterials;

		TArray<FNTCBoundSlot> Slots;
		FString Reason;
		const ECollectSlotResult Result = CollectSlots(Material, Settings, Slots, &Stats, Reason);
		switch (Result)
		{
		case ECollectSlotResult::Eligible:
		{
			++Report.EligibleMaterials;
			const FString Key = CombinationKey(Slots);
			if (!UniqueSetNtcBytes.Contains(Key))
			{
				UniqueSetNtcBytes.Add(Key, EstimateSetNtcBytes(Slots, Settings));
			}
			break;
		}
		case ECollectSlotResult::AllVT:
			++Report.SkippedAllVTMaterials;
			break;
		case ECollectSlotResult::OverBudget:
			++Report.SkippedOverBudgetMaterials;
			break;
		case ECollectSlotResult::LowBenefit:
			++Report.SkippedLowBenefitMaterials;
			break;
		default:
			++Report.SkippedOtherMaterials;
			break;
		}
	}

	auto AccumulatePixels = [](const TSet<const UTexture2D*>& Textures) -> double
	{
		double Total = 0.0;
		for (const UTexture2D* Tex : Textures)
		{
			int32 W = 0;
			int32 H = 0;
			GetTextureDimensions(Tex, W, H);
			if (W > 0 && H > 0)
			{
				Total += static_cast<double>(W) * static_cast<double>(H);
			}
		}
		return Total;
	};

	const double VTPixels = AccumulatePixels(Stats.VTTextures);
	const double NonVTPixels = AccumulatePixels(Stats.NonVTTextures);
	const double TotalPixels = VTPixels + NonVTPixels;

	Report.VTTextureCount = Stats.VTTextures.Num();
	Report.NonVTTextureCount = Stats.NonVTTextures.Num();
	Report.EligibleNonVTTextureCount = Stats.EligibleTextureBcnBytes.Num();
	Report.EligibleTextureSets = UniqueSetNtcBytes.Num();
	Report.NonVTPixelRatio = (TotalPixels > 0.0) ? static_cast<float>(NonVTPixels / TotalPixels) : 0.0f;

	double TotalBcnBytes = 0.0;
	for (const TPair<const UTexture2D*, double>& Pair : Stats.EligibleTextureBcnBytes)
	{
		TotalBcnBytes += Pair.Value;
	}
	double TotalNtcBytes = 0.0;
	for (const TPair<FString, double>& Pair : UniqueSetNtcBytes)
	{
		TotalNtcBytes += Pair.Value;
	}

	Report.EstimatedBcnMB = static_cast<float>(TotalBcnBytes / kBytesPerMiB);
	Report.EstimatedNtcMB = static_cast<float>(TotalNtcBytes / kBytesPerMiB);
	Report.EstimatedNetSavingsMB = Report.EstimatedBcnMB - Report.EstimatedNtcMB - Report.RuntimeOverheadMB;
	Report.EstimatedSavingsPercent = (Report.EstimatedBcnMB > 0.0f)
		? (Report.EstimatedNetSavingsMB / Report.EstimatedBcnMB) * 100.0f
		: 0.0f;

	// 双门槛判决：非 VT 占比 + 扣除 libntc.dll 后的净省包体都必须达标。
	if (Report.EligibleTextureSets == 0)
	{
		Report.Verdict = ENTCPreflightVerdict::Blocked;
		Report.VerdictReason = (Report.VTTextureCount > 0 && Report.NonVTTextureCount == 0)
			? TEXT("All textures in this folder use Virtual Texture Streaming. v1 On-Load only supports non-VT textures.")
			: TEXT("No eligible non-VT texture sets passed channel/resolution/anti-inflation checks.");
	}
	else if (Report.NonVTPixelRatio < Settings.MinNonVTPixelRatio)
	{
		Report.Verdict = ENTCPreflightVerdict::Blocked;
		Report.VerdictReason = FString::Printf(
			TEXT("Non-VT pixel area ratio (%.1f%%) is below MinNonVTPixelRatio (%.1f%%). Virtual Textures dominate this folder; v1 On-Load is not cost-effective."),
			Report.NonVTPixelRatio * 100.0f,
			Settings.MinNonVTPixelRatio * 100.0f);
	}
	else if (Report.EstimatedNetSavingsMB <= 0.0f)
	{
		Report.Verdict = ENTCPreflightVerdict::Blocked;
		Report.VerdictReason = FString::Printf(
			TEXT("Estimated net package savings (%.2f MB) is non-positive after libntc.dll overhead (%.2f MB)."),
			Report.EstimatedNetSavingsMB,
			Report.RuntimeOverheadMB);
	}
	else if (Report.EstimatedNetSavingsMB < Settings.MinNetSavingsMB)
	{
		Report.Verdict = ENTCPreflightVerdict::Blocked;
		Report.VerdictReason = FString::Printf(
			TEXT("Estimated net package savings (%.2f MB) is below MinNetSavingsMB (%.2f MB) required to justify On-Load decode overhead."),
			Report.EstimatedNetSavingsMB,
			Settings.MinNetSavingsMB);
	}
	else if (Report.NonVTPixelRatio < 0.75f || Report.EstimatedNetSavingsMB < Settings.MinNetSavingsMB * 1.5f)
	{
		Report.Verdict = ENTCPreflightVerdict::Marginal;
		Report.VerdictReason = TEXT("Meets minimum breakeven thresholds, but margin is modest. Verify loading-time trade-off on target hardware.");
	}
	else
	{
		Report.Verdict = ENTCPreflightVerdict::Recommended;
		Report.VerdictReason = TEXT("Non-VT textures dominate and estimated package savings cleanly exceed runtime overhead.");
	}

	UE_LOG(LogNTC, Display,
		TEXT("Mode=OnLoad Asset=%s API=None Phase=Preflight verdict=%s non_vt_ratio=%.3f sets=%d est_bcn_mb=%.2f est_ntc_mb=%.2f net_savings_mb=%.2f reason=\"%s\""),
		*Path,
		VerdictLabel(Report.Verdict),
		Report.NonVTPixelRatio,
		Report.EligibleTextureSets,
		Report.EstimatedBcnMB,
		Report.EstimatedNtcMB,
		Report.EstimatedNetSavingsMB,
		*Report.VerdictReason);

	if (bShowDialog)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(FormatPreflightReport(Report)));
	}
	return Report;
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

	// 为 MIC 生成剥离版中间 MI_*_NTC：保留标量、向量、静态开关与非 NTC 辅助贴图，断开对已接管源贴图的硬引用。
	const FString StrippedName = FString::Printf(TEXT("%s_NTC"), *SourceMIC->GetName());
	UMaterialInstanceConstant* StrippedMI = Cast<UMaterialInstanceConstant>(CreateAsset(DestFolder, StrippedName, UMaterialInstanceConstant::StaticClass()));
	if (!StrippedMI)
	{
		return BaseMaterial;
	}
	StrippedMI->SetParentEditorOnly(BaseMaterial, false);
	StrippedMI->CopyMaterialUniformParametersEditorOnly(SourceMIC, /*bIncludeStaticParams=*/true);
	StrippedMI->BasePropertyOverrides = SourceMIC->BasePropertyOverrides;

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

bool BindFolderInternal(const FString& Folder, const bool bShowDialog, const bool bAutoQueueCompress, const bool bIgnorePreflightGate)
{
	FString Path = Folder;
	Path.RemoveFromEnd(TEXT("/"));
	if (!FPackageName::IsValidLongPackageName(Path))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind invalid folder"), *Folder);
		return false;
	}

	const FNTCPreflightConfig Settings = LoadPreflightConfig();

	// 绑定前先跑预检门控：只有非 VT 占比与预计净省包体双双达标时才自动落盘资产。
	const FNTCPreflightReport Report = AnalyzeFolderInternal(Path, /*bShowDialog=*/false);
	if (Settings.bEnablePreflightGate && !bIgnorePreflightGate && Report.Verdict == ENTCPreflightVerdict::Blocked)
	{
		UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind blocked by preflight gate: %s"),
			*Path, *Report.VerdictReason);
		if (bShowDialog)
		{
			const FString BlockedMsg = FString::Printf(
				TEXT("Binding aborted by NTC Preflight Gate (no assets were created).\n\n%s"),
				*FormatPreflightReport(Report));
			FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(BlockedMsg));
		}
		return false;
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
		FString Reason;
		if (CollectSlots(Material, Settings, Slots, nullptr, Reason) != ECollectSlotResult::Eligible)
		{
			++Skipped;
			UE_LOG(LogNTC, Warning, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind skipped: %s"), *Material->GetPathName(), *Reason);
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
			TextureSet->BitsPerPixel = Settings.DefaultBitsPerPixel;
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
		TEXT("NTC Folder Binding Complete\n")
		TEXT("Folder: %s\n")
		TEXT("Preflight Verdict: %s (Non-VT %.1f%%, est. net savings %+.2f MB)\n\n")
		TEXT("Materials scanned: %d\n")
		TEXT("TextureSets created: %d\n")
		TEXT("Materials reusing existing TextureSet: %d\n")
		TEXT("Bindings created: %d\n")
		TEXT("Materials skipped: %d\n")
		TEXT("Queued for CUDA compression: %d\n\n")
		TEXT("Assets created under %s (not saved yet)."),
		*Path,
		VerdictLabel(Report.Verdict),
		Report.NonVTPixelRatio * 100.0f,
		Report.EstimatedNetSavingsMB,
		Report.TotalMaterials,
		CreatedSets,
		ReusedMaterials,
		CreatedBindings,
		Skipped,
		QueuedSets.Num(),
		*DestFolder);
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=None Phase=Bind materials=%d sets=%d reused=%d bindings=%d skipped=%d queued=%d"),
		*Path, Report.TotalMaterials, CreatedSets, ReusedMaterials, CreatedBindings, Skipped, QueuedSets.Num());
	if (bShowDialog)
	{
		FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Summary));
	}
	return true;
}

void ExecuteAnalyzeFolder(const FToolMenuContext& Context)
{
	const UContentBrowserFolderContext* FolderContext = Context.FindContext<UContentBrowserFolderContext>();
	if (!FolderContext || FolderContext->SelectedPackagePaths.Num() == 0)
	{
		return;
	}
	for (const FString& Path : FolderContext->SelectedPackagePaths)
	{
		AnalyzeFolderInternal(Path, /*bShowDialog=*/true);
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
		FMessageDialog::Open(EAppMsgType::Ok, LOCTEXT("ReadOnly", "This folder is read-only. Select a writable folder under /Game/."));
		return;
	}
	for (const FString& Path : FolderContext->SelectedPackagePaths)
	{
		BindFolderInternal(Path, /*bShowDialog=*/true, /*bAutoQueueCompress=*/true, /*bIgnorePreflightGate=*/false);
	}
}

void ExecuteCreateVTLayersForSelectedSets(const FToolMenuContext& Context)
{
	const UContentBrowserAssetContextMenuContext* AssetContext = Context.FindContext<UContentBrowserAssetContextMenuContext>();
	if (!AssetContext)
	{
		return;
	}
	const TArray<UNTCTextureSet*> SelectedSets = AssetContext->LoadSelectedObjects<UNTCTextureSet>();
	if (SelectedSets.Num() == 0)
	{
		return;
	}

	int32 TotalLayers = 0;
	for (UNTCTextureSet* Set : SelectedSets)
	{
		const TArray<UNTCVirtualTextureLayer*> Layers = UNTCEditorLibrary::CreateVirtualTextureLayersForSet(Set);
		TotalLayers += Layers.Num();
	}

	const FString Summary = FString::Printf(
		TEXT("Plan A VT Layers Ready\n\nTextureSets processed: %d\nUNTCVirtualTextureLayer assets created/updated: %d\n\nAssign these VTL_* assets directly to Virtual Texture parameter slots on a VT Material Instance."),
		SelectedSets.Num(),
		TotalLayers);
	FMessageDialog::Open(EAppMsgType::Ok, FText::FromString(Summary));
}

void RegisterFolderMenu()
{
	FToolMenuOwnerScoped OwnerScoped(FToolMenuOwner(TEXT("NTCEditor")));
	UToolMenu* Menu = UToolMenus::Get()->ExtendMenu("ContentBrowser.FolderContextMenu");
	FToolMenuSection& Section = Menu->FindOrAddSection("NTC", LOCTEXT("NTCSection", "NTC"));
	Section.AddMenuEntry(
		"NTCAnalyzeFolder",
		LOCTEXT("AnalyzeFolder", "Analyze Folder for NTC (Preflight)"),
		LOCTEXT("AnalyzeFolderTip", "Read-only scan: reports non-VT texture ratio and estimated net package savings after libntc.dll overhead."),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&ExecuteAnalyzeFolder));
	Section.AddMenuEntry(
		"NTCBindFolder",
		LOCTEXT("BindFolder", "Create NTC Bindings for Folder"),
		LOCTEXT("BindFolderTip", "Creates NTC TextureSets and MaterialBindings for eligible non-VT materials when preflight breakeven thresholds are met."),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&ExecuteBindFolder));

	UToolMenu* SetMenu = UToolMenus::Get()->ExtendMenu("ContentBrowser.AssetContextMenu.NTCTextureSet");
	FToolMenuSection& SetSection = SetMenu->FindOrAddSection("NTC", LOCTEXT("NTCSection", "NTC"));
	SetSection.AddMenuEntry(
		"NTCCreateVTLayers",
		LOCTEXT("CreateVTLayers", "Create VT Layers (Plan A)"),
		LOCTEXT("CreateVTLayersTip", "Creates or updates UNTCVirtualTextureLayer proxy assets for every channel slot of the selected NTC TextureSet."),
		FSlateIcon(),
		FToolMenuExecuteAction::CreateStatic(&ExecuteCreateVTLayersForSelectedSets));
}

FDelegateHandle GMenuStartupHandle;

} // namespace

FNTCPreflightReport NTCEditor_AnalyzeFolder(const FString& Folder, const bool bShowDialog)
{
	return AnalyzeFolderInternal(Folder, bShowDialog);
}

bool NTCEditor_BindFolder(const FString& Folder, const bool bShowDialog, const bool bAutoQueueCompress, const bool bIgnorePreflightGate)
{
	return BindFolderInternal(Folder, bShowDialog, bAutoQueueCompress, bIgnorePreflightGate);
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
