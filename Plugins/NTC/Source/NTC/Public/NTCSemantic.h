#pragma once

#include "CoreMinimal.h"
#include "NTCSemantic.generated.h"

/**
 * 一套贴图集里的通道身份。
 * 语义键（Semantic key）是 .ntc 里这条通道的名字，用来在解码后找到该填进材质的哪张图。
 */
UENUM(BlueprintType)
enum class ENTCChannelSemantic : uint8
{
	Albedo UMETA(DisplayName = "Albedo"),
	Normal UMETA(DisplayName = "Normal"),
	Roughness UMETA(DisplayName = "Roughness"),
	Metallic UMETA(DisplayName = "Metallic"),
	AO UMETA(DisplayName = "AO"),
	Emissive UMETA(DisplayName = "Emissive"),
};

/** 块压缩格式。数值和 LibNTC 的 BC1/4/5/7 对齐，这样没链 SDK 的代码也能记格式。 */
UENUM()
enum class ENTCBCFormat : uint8
{
	BC1 = 1,
	BC4 = 4,
	BC5 = 5,
	BC7 = 7,
};

struct FNTCSignatureSlot
{
	FString SemanticKey;
	FString AssetPath;
	int32 Width = 0;
	int32 Height = 0;
};

/** 写进 .ntc、也写进材质参数默认名的规范键，例如 albedo。 */
NTC_API const TCHAR* NTCCanonicalSemanticKey(ENTCChannelSemantic Semantic);

/** 材质里默认识的参数名。绑定上的 remap 可以盖掉它。 */
NTC_API FName NTCDefaultParameterName(ENTCChannelSemantic Semantic);

NTC_API int32 NTCChannelCount(ENTCChannelSemantic Semantic, bool bAlbedoHasAlpha);
NTC_API bool NTCIsSRGB(ENTCChannelSemantic Semantic);
NTC_API ENTCBCFormat NTCBlockFormat(ENTCChannelSemantic Semantic);

/**
 * 名字先按回退表精确匹配（大小写、下划线忽略）。
 * 都未命中时，emission 用前缀 "emiss"，兼容旧文件里的 emissive。
 */
NTC_API bool NTCTryParseSemantic(const FString& Name, ENTCChannelSemantic& OutSemantic);

/**
 * 签名 = 布局版本 | bpp | 步数 | LibNTC 版本 | 每个槽位的键、路径、尺寸。
 * 只认路径和尺寸，不认像素内容：换图但不改尺寸和路径时，签名不会变。这是沿用的契约，不是漏检。
 */
NTC_API FString NTCBuildSourceSignature(float BitsPerPixel, int32 TrainingSteps, const FString& LibraryVersion, TArrayView<const FNTCSignatureSlot> Slots);
