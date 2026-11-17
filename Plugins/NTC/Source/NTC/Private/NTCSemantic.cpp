#include "NTCSemantic.h"

namespace
{

struct FSemanticKey
{
	ENTCChannelSemantic Semantic;
	const TCHAR* Key;
};

// 顺序就是回退顺序。比较前会去掉下划线和空格并转小写。
const FSemanticKey GKeys[] = {
	{ENTCChannelSemantic::Albedo, TEXT("ntcsem:albedo")},
	{ENTCChannelSemantic::Albedo, TEXT("albedo")},
	{ENTCChannelSemantic::Albedo, TEXT("diffuse")},
	{ENTCChannelSemantic::Albedo, TEXT("basecolor")},
	{ENTCChannelSemantic::Albedo, TEXT("color")},
	{ENTCChannelSemantic::Normal, TEXT("ntcsem:normal")},
	{ENTCChannelSemantic::Normal, TEXT("normal")},
	{ENTCChannelSemantic::Roughness, TEXT("ntcsem:rough")},
	{ENTCChannelSemantic::Roughness, TEXT("rough")},
	{ENTCChannelSemantic::Roughness, TEXT("roughness")},
	{ENTCChannelSemantic::Metallic, TEXT("ntcsem:metal")},
	{ENTCChannelSemantic::Metallic, TEXT("metal")},
	{ENTCChannelSemantic::Metallic, TEXT("metallic")},
	{ENTCChannelSemantic::AO, TEXT("ntcsem:occlusion")},
	{ENTCChannelSemantic::AO, TEXT("occlusion")},
	{ENTCChannelSemantic::AO, TEXT("ambient")},
	{ENTCChannelSemantic::AO, TEXT("ao")},
};

FString CompactKey(const FString& Name)
{
	FString Out;
	Out.Reserve(Name.Len());
	for (const TCHAR Char : Name)
	{
		if (FChar::IsAlnum(Char) || Char == TEXT(':'))
		{
			Out.AppendChar(FChar::ToLower(Char));
		}
	}
	return Out;
}

} // namespace

const TCHAR* NTCCanonicalSemanticKey(const ENTCChannelSemantic Semantic)
{
	switch (Semantic)
	{
	case ENTCChannelSemantic::Albedo: return TEXT("albedo");
	case ENTCChannelSemantic::Normal: return TEXT("normal");
	case ENTCChannelSemantic::Roughness: return TEXT("roughness");
	case ENTCChannelSemantic::Metallic: return TEXT("metallic");
	case ENTCChannelSemantic::AO: return TEXT("ao");
	case ENTCChannelSemantic::Emissive: return TEXT("emission");
	default: return TEXT("unknown");
	}
}

FName NTCDefaultParameterName(const ENTCChannelSemantic Semantic)
{
	switch (Semantic)
	{
	case ENTCChannelSemantic::Albedo: return TEXT("BaseColor");
	case ENTCChannelSemantic::Normal: return TEXT("Normal");
	case ENTCChannelSemantic::Roughness: return TEXT("Roughness");
	case ENTCChannelSemantic::Metallic: return TEXT("Metallic");
	case ENTCChannelSemantic::AO: return TEXT("AO");
	case ENTCChannelSemantic::Emissive: return TEXT("Emissive");
	default: return NAME_None;
	}
}

int32 NTCChannelCount(const ENTCChannelSemantic Semantic, const bool bAlbedoHasAlpha)
{
	switch (Semantic)
	{
	case ENTCChannelSemantic::Albedo: return bAlbedoHasAlpha ? 4 : 3;
	case ENTCChannelSemantic::Normal: return 3;
	case ENTCChannelSemantic::Roughness: return 1;
	case ENTCChannelSemantic::Metallic: return 1;
	case ENTCChannelSemantic::AO: return 1;
	case ENTCChannelSemantic::Emissive: return 3;
	default: return 0;
	}
}

bool NTCIsSRGB(const ENTCChannelSemantic Semantic)
{
	return Semantic == ENTCChannelSemantic::Albedo || Semantic == ENTCChannelSemantic::Emissive;
}

ENTCBCFormat NTCBlockFormat(const ENTCChannelSemantic Semantic)
{
	switch (Semantic)
	{
	case ENTCChannelSemantic::Roughness:
	case ENTCChannelSemantic::Metallic:
	case ENTCChannelSemantic::AO:
		return ENTCBCFormat::BC4;
	default:
		return ENTCBCFormat::BC7;
	}
}

bool NTCTryParseSemantic(const FString& Name, ENTCChannelSemantic& OutSemantic)
{
	const FString Compact = CompactKey(Name);
	if (Compact.IsEmpty())
	{
		return false;
	}
	for (const FSemanticKey& Key : GKeys)
	{
		if (Compact == Key.Key)
		{
			OutSemantic = Key.Semantic;
			return true;
		}
	}
	// 旧文件只保证 emission 带 "emiss" 前缀，不是整词。
	if (Compact.Contains(TEXT("emiss")))
	{
		OutSemantic = ENTCChannelSemantic::Emissive;
		return true;
	}
	return false;
}

FString NTCBuildSourceSignature(const float BitsPerPixel, const int32 TrainingSteps, const FString& LibraryVersion, const TArrayView<const FNTCSignatureSlot> Slots)
{
	TArray<FNTCSignatureSlot> Ordered(Slots.GetData(), Slots.Num());
	Ordered.Sort([](const FNTCSignatureSlot& A, const FNTCSignatureSlot& B)
	{
		return A.SemanticKey < B.SemanticKey;
	});

	FString Signature = FString::Printf(TEXT("layout=onload-1|bpp=%.2f|steps=%d|libntc=%s"), BitsPerPixel, TrainingSteps, *LibraryVersion);
	for (const FNTCSignatureSlot& Slot : Ordered)
	{
		Signature += FString::Printf(TEXT("|%s=%s|%dx%d"), *Slot.SemanticKey, *Slot.AssetPath, Slot.Width, Slot.Height);
	}
	return Signature;
}
