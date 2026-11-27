#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialLayersFunctions.h"
#include "NTCInferenceMode.h"
#include "NTCSemantic.h"
#include "Serialization/BulkData.h"
#include "NTCTextureSet.generated.h"

class UTexture2D;

/**
 * 一条源图在贴图集里的槽。
 * 语义决定通道数、sRGB 和 BCn；ParameterName 空着就用 BaseColor / Normal 这套默认名。
 * ParameterAssociation / ParameterLayerIndex 用于支持 Layered Material 与 Material Function 的层参数。
 */
USTRUCT(BlueprintType)
struct FNTCChannelSlot
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;

	/** 空则用该语义的默认材质参数名。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	FName ParameterName;

	/** 材质参数所属域：普通材质为 GlobalParameter；材质层为 LayerParameter / BlendParameter。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	TEnumAsByte<EMaterialParameterAssociation> ParameterAssociation = GlobalParameter;

	/** 材质层索引；GlobalParameter 时固定为 INDEX_NONE (-1)。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC")
	int32 ParameterLayerIndex = INDEX_NONE;

#if WITH_EDITORONLY_DATA
	/** 只在编辑器里。蓝图看不到它，因为打包后这个字段不存在。 */
	UPROPERTY(EditAnywhere, Category = "NTC")
	TObjectPtr<UTexture2D> Source = nullptr;
#endif
};

/**
 * L0：一份 .ntc 和它的语义表。不决定用 On-Load 还是 On-Sample。
 * 字节在 BulkData 里，随包走。解码出的 BCn 是临时对象，不进包。
 */
UCLASS(BlueprintType)
class NTC_API UNTCTextureSet : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "NTC", meta = (ClampMin = "0.5", ClampMax = "20"))
	float BitsPerPixel = 5.f;

	/** PickLatentShape 对齐之后的实际码率。请求值仍是上面的 BitsPerPixel。 */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	float ActualBitsPerPixel = 0.f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "NTC", meta = (ClampMin = "1000", ClampMax = "200000"))
	int32 TrainingSteps = 20000;

	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = "NTC")
	FString SourceSignature;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "NTC")
	TArray<FNTCChannelSlot> Channels;

	UPROPERTY(VisibleAnywhere, Transient, Category = "NTC")
	int32 TrainingStep = 0;

	UPROPERTY(VisibleAnywhere, Transient, Category = "NTC")
	int32 TrainingStepTotal = 0;

	UPROPERTY(VisibleAnywhere, Transient, Category = "NTC")
	float TrainingLoss = 0.f;

	virtual void Serialize(FArchive& Ar) override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

	UFUNCTION(CallInEditor, Category = "NTC")
	void Compress();

	UFUNCTION(CallInEditor, Category = "NTC")
	void CancelCompress();
#endif

	/** 第一次成功后缓存。失败不占缓存，下次还能再试。 */
	UFUNCTION(BlueprintCallable, Category = "NTC")
	bool EnsureDecoded();

	UFUNCTION(BlueprintCallable, Category = "NTC")
	UTexture2D* GetTextureBySemantic(ENTCChannelSemantic Semantic);

	/** 按槽位索引取解码后的贴图：支持同一语义出现多次（如多层材质 / Detail 贴图），同时兼容旧 .ntc。 */
	UFUNCTION(BlueprintCallable, Category = "NTC")
	UTexture2D* GetTextureBySlot(int32 SlotIndex);

	/** 生成写入 .ntc 的通道键：单次出现的语义保持规范键兼容旧资产，重复语义追加 #SlotIndex 消歧。 */
	FString GetChannelKeyForSlot(int32 SlotIndex) const;

	UFUNCTION(BlueprintCallable, Category = "NTC")
	void InvalidateDecoded();

	int64 GetPayloadSize() const;
	/** 只读拷贝 .ntc 压缩载荷字节，供方案 A VT Producer 在不触发 On-Load 全图解码的前提下解析元数据与 Latent。 */
	bool CopyCompressedPayload(TArray<uint8>& OutBytes) const;
	void SetCompressedPayload(const TArray<uint8>& Bytes, const FString& NewSignature, float ActualBitsPerPixel);

	UPROPERTY(Transient, DuplicateTransient)
	TArray<TObjectPtr<UTexture2D>> DecodedTextures;

	UPROPERTY(Transient, DuplicateTransient)
	TArray<FName> DecodedNames;

private:
	FByteBulkData NtcPayload;
	bool bDecoded = false;
};
