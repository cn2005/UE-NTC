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
};
