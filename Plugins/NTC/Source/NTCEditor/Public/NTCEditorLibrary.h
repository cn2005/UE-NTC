#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "NTCEditorLibrary.generated.h"

class UNTCTextureSet;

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

	/** 无弹窗为文件夹内所有材质批量建立 NTC 绑定与贴图集。 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static void BindFolder(const FString& FolderPath, bool bShowDialog = false, bool bAutoQueueCompress = false);

	/**
	 * 整关自动绑定：遍历 World 中所有 Actor 的所有 MeshComponent 材质槽，
	 * 匹配已有 UNTCMaterialBinding 后将槽位替换为无源贴图引用的 ParentMaterial，
	 * 并自动挂载 UNTCMaterialBindingComponent（支持多槽位与多组件）。
	 * 返回成功绑定的材质槽总数。
	 */
	UFUNCTION(BlueprintCallable, Category = "NTC|Editor")
	static int32 BindLevelActors(UWorld* World);
};
