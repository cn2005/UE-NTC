#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "NTCEditorLibrary.generated.h"

class UMaterialInstanceConstant;
class UMaterialInterface;
class UNTCTextureSet;
class UNTCVirtualTextureLayer;

/** 文件夹 NTC On-Load 预检结论。 */
UENUM(BlueprintType)
enum class ENTCPreflightVerdict : uint8
{
	/** 满足非 VT 占比与净省包体门槛，推荐使用 NTC On-Load。 */
	Recommended,
	/** 刚过盈亏平衡门槛但余量偏薄，建议人工复核加载耗时权衡。 */
	Marginal,
	/** 未达到优化生效门槛（VT 占比过高、净省为负/不足或无可压贴图集），默认拦截。 */
	Blocked
};

/** 文件夹 NTC On-Load 适用性与盈亏平衡预检报告。 */
USTRUCT(BlueprintType)
struct NTCEDITOR_API FNTCPreflightReport
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	FString FolderPath;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	ENTCPreflightVerdict Verdict = ENTCPreflightVerdict::Blocked;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	FString VerdictReason;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 TotalMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 EligibleMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 EligibleTextureSets = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 SkippedAllVTMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 SkippedLowBenefitMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 SkippedOverBudgetMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 SkippedOtherMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 VTTextureCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 NonVTTextureCount = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	int32 EligibleNonVTTextureCount = 0;

	/** 非 VT 贴图像素面积占总贴图像素面积的比例（0..1）。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float NonVTPixelRatio = 0.0f;

	/** 符合条件的唯一非 VT 源贴图估算打包体积（BCn Mip 链 + Oodle/Deflate，MB）。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float EstimatedBcnMB = 0.0f;

	/** 对应唯一 NTC 贴图集的估算打包体积（MB）。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float EstimatedNtcMB = 0.0f;

	/** libntc.dll 固定运行库开销（MB）。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float RuntimeOverheadMB = 6.67f;

	/** 扣除运行库开销后的预计净省包体（MB）。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float EstimatedNetSavingsMB = 0.0f;

	/** 净省包体占原 BCn 估算打包体积的百分比。 */
	UPROPERTY(BlueprintReadOnly, Category = "NTC|Preflight")
	float EstimatedSavingsPercent = 0.0f;
};

/** 方案 A（VT Page Producer）整目录批量接入报告。 */
USTRUCT(BlueprintType)
struct NTCEDITOR_API FNTCPlanAVTBatchReport
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	FString FolderPath;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	FString OutputFolder;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	bool bDryRun = true;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 ScannedMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 EligibleMaterials = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 MatchedVTSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 AlreadyBoundVTSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 UniqueVTSourceTextures = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 PlannedTextureSets = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 SplitChunks = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 SkippedSmallSlots = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 SkippedLowBenefitChunks = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 CreatedOrUpdatedSets = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 CompressedSets = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 FailedCompressSets = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 CreatedOrUpdatedLayers = 0;

	UPROPERTY(BlueprintReadOnly, Category = "NTC|VirtualTexture")
	int32 ReplacedMaterialSlots = 0;
};

/**
 * 编辑器自动化与批处理入口（供 Python / Editor Utility Blueprint 调用）。
 */
UCLASS()
class NTCEDITOR_API UNTCEditorLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** 同步执行 CUDA 压缩，用于自动化测试与批处理管线（阻塞至完成）。 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static bool CompressTextureSetSync(UNTCTextureSet* TextureSet, FString& OutError);

	/**
	 * 只读预检：扫描目标文件夹内所有材质与贴图，计算非 VT 占比与扣除 libntc.dll 后的预计净省包体。
	 * 不创建或修改任何资产。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static FNTCPreflightReport AnalyzeFolder(const FString& FolderPath, bool bShowDialog = false);

	/**
	 * 为文件夹内符合条件的非 VT 材质批量建立 NTC 绑定与贴图集。
	 * 默认执行预检门控：未达标时中止并返回 false；设置 bIgnorePreflightGate = true 可显式强制执行。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static bool BindFolder(
		const FString& FolderPath,
		bool bShowDialog = false,
		bool bAutoQueueCompress = false,
		bool bIgnorePreflightGate = false);

	/**
	 * 整关自动绑定：遍历 World 中所有 Actor 的所有 MeshComponent 材质槽，
	 * 匹配已有 UNTCMaterialBinding 后将槽位替换为无源贴图引用的 ParentMaterial，
	 * 并自动挂载 UNTCMaterialBindingComponent（支持多槽位与多组件）。
	 * BindingFolderFilter 非空时仅使用该路径前缀下的 UNTCMaterialBinding，避免多组资产串台。
	 * 返回成功绑定的材质槽总数。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static int32 BindLevelActors(UWorld* World, const FString& BindingFolderFilter = TEXT(""));

	/**
	 * 替换指定目录下所有 StaticMesh 默认材质槽中匹配 UNTCMaterialBinding 的原 MI 为剥离版 ParentMaterial，
	 * 断开 StaticMesh 资产对源贴图的 Cook 硬引用。返回替换的槽位数。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static int32 ReplaceStaticMeshMaterialsWithNTC(const FString& FolderPath, const FString& BindingFolderFilter = TEXT(""));

	/**
	 * 方案 A（VT Page Producer）：为指定 UNTCTextureSet 的全部有效通道槽幂等生成或更新 UNTCVirtualTextureLayer 代理资产。
	 * OutputFolder 为空时默认输出到 TextureSet 所在目录；生成的代理资产命名为 VTL_<SetName>_<SlotParam>。
	 * bBindFallbackSourceVT 默认为 false，避免 Shipping Cook 通过 FallbackSourceVT 硬引用将源 VT 贴图打进 .pak。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|VirtualTexture")
	static TArray<UNTCVirtualTextureLayer*> CreateVirtualTextureLayersForSet(
		UNTCTextureSet* TextureSet,
		const FString& OutputFolder = TEXT(""),
		int32 TileSize = 128,
		int32 TileBorderSize = 4,
		bool bWrapBorder = true,
		bool bBindFallbackSourceVT = false);

	/**
	 * 方案 A（VT Page Producer）：基于源材质/主材质与 UNTCTextureSet 幂等生成或更新标准 VT 材质实例，
	 * 自动生成各槽位 UNTCVirtualTextureLayer 并绑定到对应的 Virtual Texture 材质参数槽。
	 * 注意：目标主材质对应参数节点的 Sampler Type 需为 Virtual Color / Virtual Normal / Virtual Linear Color 等 VT 类型。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|VirtualTexture")
	static UMaterialInstanceConstant* CreateVirtualTextureMaterialInstance(
		UMaterialInterface* SourceOrParentMaterial,
		UNTCTextureSet* TextureSet,
		const FString& OutputFolder = TEXT(""),
		const FString& AssetName = TEXT(""),
		int32 TileSize = 128,
		int32 TileBorderSize = 4,
		bool bWrapBorder = true,
		bool bBindFallbackSourceVT = false);

	/**
	 * 方案 A（VT Page Producer）整目录批量接入：
	 * 扫描 FolderPath 下所有 MaterialInstanceConstant 的 /Game/ Virtual Texture 槽位，
	 * 按同分辨率分桶、超 16 通道/8 槽位自动拆分并跨材质去重，幂等生成 UNTCTextureSet 与 UNTCVirtualTextureLayer，
	 * 原位替换 MI 参数槽（零改动 StaticMesh / PackedLevelActor / 关卡 / 主材质）。
	 * bDryRun=true 时仅执行只读规划与日志输出，不创建或修改任何资产。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|VirtualTexture")
	static FNTCPlanAVTBatchReport ConvertFolderToPlanAVT(
		const FString& FolderPath,
		const FString& OutputFolder = TEXT(""),
		bool bDryRun = true,
		bool bAutoCompressSync = false,
		bool bBindFallbackSourceVT = false,
		int32 TileSize = 128,
		int32 TileBorderSize = 4,
		bool bWrapBorder = true,
		int32 MinTextureDimension = 512,
		int32 MinChannelsPerSet = 3);

	/**
	 * 方案 A（VT Page Producer）一键还原：
	 * 扫描 FolderPath 下所有 MaterialInstanceConstant，将绑定到 UNTCVirtualTextureLayer 的槽位
	 * 经由关联 UNTCTextureSet 的编辑器源图恢复为原源 VT 贴图。返回还原的槽位数。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|VirtualTexture")
	static int32 RestorePlanAVTMaterialsInFolder(const FString& FolderPath);
};
