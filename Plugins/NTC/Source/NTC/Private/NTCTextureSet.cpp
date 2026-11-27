#include "NTCTextureSet.h"

#include "Core/NtcDecode.h"
#include "NTCEditorBridge.h"
#include "NTCLog.h"
#include "NTCSubsystem.h"

#include "Engine/Texture2D.h"
#include "TextureResource.h"
#include "UObject/AssetRegistryTagsContext.h"

namespace
{

EPixelFormat PixelFormatForBc(const int32 BcFormat)
{
	switch (BcFormat)
	{
	case 1: return PF_DXT1;
	case 4: return PF_BC4;
	case 5: return PF_BC5;
	default: return PF_BC7;
	}
}

UTexture2D* CreateBcnTexture(UObject* Outer, const NtcDecodedTexture& Decoded)
{
	if (Decoded.mip_bytes.size() == 0 || Decoded.bc_bytes.empty())
	{
		return nullptr;
	}
	UTexture2D* Texture = NewObject<UTexture2D>(Outer, NAME_None, RF_Transient);
	Texture->SRGB = Decoded.srgb;
	Texture->NeverStream = true;
	Texture->VirtualTextureStreaming = false;
	Texture->LODGroup = TEXTUREGROUP_World;

	FTexturePlatformData* PlatformData = new FTexturePlatformData();
	PlatformData->SizeX = Decoded.width;
	PlatformData->SizeY = Decoded.height;
	PlatformData->PixelFormat = PixelFormatForBc(Decoded.bc_format);
	PlatformData->SetNumSlices(1);

	int64 Offset = 0;
	const int32 MipCount = static_cast<int32>(Decoded.mip_bytes.size());
	for (int32 Mip = 0; Mip < MipCount; ++Mip)
	{
		const int32 MipBytes = Decoded.mip_bytes[static_cast<size_t>(Mip)];
		if (MipBytes <= 0 || Offset + MipBytes > static_cast<int64>(Decoded.bc_bytes.size()))
		{
			delete PlatformData;
			return nullptr;
		}
		const int32 MipWidth = FMath::Max(Decoded.width >> Mip, 1);
		const int32 MipHeight = FMath::Max(Decoded.height >> Mip, 1);
		FTexture2DMipMap* MipMap = new FTexture2DMipMap(MipWidth, MipHeight, 1);
		MipMap->BulkData.Lock(LOCK_READ_WRITE);
		void* Dest = MipMap->BulkData.Realloc(MipBytes);
		FMemory::Memcpy(Dest, Decoded.bc_bytes.data() + Offset, MipBytes);
		MipMap->BulkData.Unlock();
		PlatformData->Mips.Add(MipMap);
		Offset += MipBytes;
	}

	Texture->SetPlatformData(PlatformData);
	Texture->UpdateResource();
	return Texture;
}

} // namespace

void UNTCTextureSet::Serialize(FArchive& Ar)
{
	Super::Serialize(Ar);
	NtcPayload.Serialize(Ar, this);
}

int64 UNTCTextureSet::GetPayloadSize() const
{
	return NtcPayload.GetBulkDataSize();
}

bool UNTCTextureSet::CopyCompressedPayload(TArray<uint8>& OutBytes) const
{
	const int64 PayloadSize = NtcPayload.GetBulkDataSize();
	if (PayloadSize <= 0)
	{
		OutBytes.Reset();
		return false;
	}

	const void* Source = NtcPayload.LockReadOnly();
	if (!Source)
	{
		NtcPayload.Unlock();
		OutBytes.Reset();
		return false;
	}

	OutBytes.SetNumUninitialized(static_cast<int32>(PayloadSize));
	FMemory::Memcpy(OutBytes.GetData(), Source, static_cast<size_t>(PayloadSize));
	NtcPayload.Unlock();
	return true;
}

void UNTCTextureSet::SetCompressedPayload(const TArray<uint8>& Bytes, const FString& NewSignature, const float InActualBitsPerPixel)
{
	InvalidateDecoded();
	if (Bytes.Num() == 0)
	{
		NtcPayload.RemoveBulkData();
		SourceSignature.Reset();
		ActualBitsPerPixel = 0.f;
		return;
	}
	NtcPayload.Lock(LOCK_READ_WRITE);
	void* Dest = NtcPayload.Realloc(Bytes.Num());
	FMemory::Memcpy(Dest, Bytes.GetData(), Bytes.Num());
	NtcPayload.Unlock();
	SourceSignature = NewSignature;
	ActualBitsPerPixel = InActualBitsPerPixel;
}

void UNTCTextureSet::InvalidateDecoded()
{
	DecodedTextures.Reset();
	DecodedNames.Reset();
	bDecoded = false;
}

bool UNTCTextureSet::EnsureDecoded()
{
	if (bDecoded)
	{
		return true;
	}
	if (!IsInGameThread())
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode must run on the game thread"), *GetName());
		return false;
	}
	const int64 PayloadSize = NtcPayload.GetBulkDataSize();
	if (PayloadSize <= 0)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode payload is empty"), *GetName());
		return false;
	}

	TArray<uint8> Bytes;
	if (!CopyCompressedPayload(Bytes))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode failed to lock payload"), *GetName());
		return false;
	}

	const double DecodeStartTime = FPlatformTime::Seconds();
	NtcDecodeResult Decoded;
	std::string Error;
	if (!ntc_decode_file(Bytes.GetData(), static_cast<size_t>(Bytes.Num()), Decoded, Error))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode %s"), *GetName(), UTF8_TO_TCHAR(Error.c_str()));
		return false;
	}
	const double UploadStartTime = FPlatformTime::Seconds();

	UObject* TransientOuter = GetTransientPackage();
	for (const NtcDecodedTexture& Texture : Decoded.textures)
	{
		UTexture2D* Created = CreateBcnTexture(TransientOuter, Texture);
		if (!Created)
		{
			InvalidateDecoded();
			UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode failed to build UTexture2D for %s"), *GetName(), UTF8_TO_TCHAR(Texture.name.c_str()));
			return false;
		}
		DecodedTextures.Add(Created);
		DecodedNames.Add(UTF8_TO_TCHAR(Texture.name.c_str()));
	}
	const double EndTime = FPlatformTime::Seconds();
	const double DecodeMs = (UploadStartTime - DecodeStartTime) * 1000.0;
	const double UploadMs = (EndTime - UploadStartTime) * 1000.0;
	bDecoded = true;
	UNTCSubsystem::RecordDecodeTiming(DecodedTextures.Num(), static_cast<float>(DecodeMs), static_cast<float>(UploadMs));
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=DX12 Phase=Decode textures=%d %dx%d bpp=%.2f decode_ms=%.2f upload_ms=%.2f total_ms=%.2f"),
		*GetName(), DecodedTextures.Num(), Decoded.width, Decoded.height, Decoded.bits_per_pixel, DecodeMs, UploadMs, DecodeMs + UploadMs);
	return true;
}

FString UNTCTextureSet::GetChannelKeyForSlot(const int32 SlotIndex) const
{
	if (!Channels.IsValidIndex(SlotIndex))
	{
		return FString();
	}
	const ENTCChannelSemantic Semantic = Channels[SlotIndex].Semantic;
	int32 SemanticCount = 0;
	for (const FNTCChannelSlot& Slot : Channels)
	{
		if (Slot.Semantic == Semantic)
		{
			++SemanticCount;
		}
	}
	const TCHAR* Canonical = NTCCanonicalSemanticKey(Semantic);
	if (SemanticCount <= 1)
	{
		return FString(Canonical);
	}
	return FString::Printf(TEXT("%s#%d"), Canonical, SlotIndex);
}

UTexture2D* UNTCTextureSet::GetTextureBySlot(const int32 SlotIndex)
{
	if (!Channels.IsValidIndex(SlotIndex))
	{
		return nullptr;
	}
	if (!bDecoded && !EnsureDecoded())
	{
		return nullptr;
	}
	const FString ExpectedKey = GetChannelKeyForSlot(SlotIndex);
	for (int32 Index = 0; Index < DecodedNames.Num() && Index < DecodedTextures.Num(); ++Index)
	{
		if (DecodedNames[Index].ToString().Equals(ExpectedKey, ESearchCase::IgnoreCase))
		{
			return DecodedTextures[Index];
		}
	}
	// 兼容旧版 .ntc：若按槽键未命中，回退到按语义查找。
	return GetTextureBySemantic(Channels[SlotIndex].Semantic);
}

UTexture2D* UNTCTextureSet::GetTextureBySemantic(const ENTCChannelSemantic Semantic)
{
	if (!bDecoded && !EnsureDecoded())
	{
		return nullptr;
	}
	for (int32 Index = 0; Index < DecodedNames.Num() && Index < DecodedTextures.Num(); ++Index)
	{
		ENTCChannelSemantic Parsed = ENTCChannelSemantic::Albedo;
		if (NTCTryParseSemantic(DecodedNames[Index].ToString(), Parsed) && Parsed == Semantic)
		{
			return DecodedTextures[Index];
		}
	}
	return nullptr;
}

#if WITH_EDITOR

void UNTCTextureSet::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	const FName PropertyName = PropertyChangedEvent.GetPropertyName();
	if (PropertyName == GET_MEMBER_NAME_CHECKED(UNTCTextureSet, SourceSignature)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UNTCTextureSet, ActualBitsPerPixel)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UNTCTextureSet, TrainingStep)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UNTCTextureSet, TrainingStepTotal)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UNTCTextureSet, TrainingLoss))
	{
		return;
	}
	NTC_RequestCompress(this, true);
}

void UNTCTextureSet::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);
	TArray<FString> Packages;
	for (const FNTCChannelSlot& Slot : Channels)
	{
		if (Slot.Source)
		{
			Packages.AddUnique(Slot.Source->GetOutermost()->GetName());
		}
	}
	Context.AddTag(UObject::FAssetRegistryTag(TEXT("NTC.SourcePackages"), FString::Join(Packages, TEXT(",")), UObject::FAssetRegistryTag::TT_Hidden));
}

void UNTCTextureSet::Compress()
{
	NTC_RequestCompress(this, false);
}

void UNTCTextureSet::CancelCompress()
{
	NTC_RequestCancelCompress(this);
}

#endif
