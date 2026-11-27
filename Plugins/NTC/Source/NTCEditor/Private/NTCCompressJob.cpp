#include "NTCCompressJob.h"

#include "NTCCompress.h"
#include "NTCDeveloperSettings.h"
#include "NTCLog.h"
#include "NTCSemantic.h"
#include "NTCTextureSet.h"

#include "Async/Async.h"
#include "Containers/Ticker.h"
#include "Engine/Texture2D.h"
#include "HAL/CriticalSection.h"
#include "ImageCore.h"
#include "Misc/ScopeLock.h"
#include "TextureResource.h"

namespace
{

FTSTicker::FDelegateHandle GTicker;
TMap<TWeakObjectPtr<UNTCTextureSet>, double> GPending;
TMap<TWeakObjectPtr<UNTCTextureSet>, TSharedPtr<TAtomic<bool>>> GCancelFlags;

struct FLiveProgress
{
	FCriticalSection Lock;
	int32 Step = 0;
	int32 Total = 0;
	float Loss = 0.f;
};

TMap<TWeakObjectPtr<UNTCTextureSet>, TSharedPtr<FLiveProgress>> GProgress;
TArray<TWeakObjectPtr<UNTCTextureSet>> GCompressQueue;
double GLastProgressPublish = 0.0;

void StartCompress(UNTCTextureSet* TextureSet);
void PumpQueue();

int32 AlignDim(const int32 Value)
{
	return FMath::Max(4, (Value + 3) & ~3);
}

int32 MipLimit(int32 Width, int32 Height)
{
	int32 Mips = 1;
	while ((Width > 1 || Height > 1) && Mips < 16)
	{
		Width = FMath::Max(1, Width / 2);
		Height = FMath::Max(1, Height / 2);
		++Mips;
	}
	return Mips;
}

void DownsampleRGBA8(const TArray<uint8>& Source, const int32 SourceWidth, const int32 SourceHeight, TArray<uint8>& Dest, int32& DestWidth, int32& DestHeight)
{
	DestWidth = FMath::Max(1, SourceWidth / 2);
	DestHeight = FMath::Max(1, SourceHeight / 2);
	Dest.SetNumUninitialized(DestWidth * DestHeight * 4);
	for (int32 Y = 0; Y < DestHeight; ++Y)
	{
		for (int32 X = 0; X < DestWidth; ++X)
		{
			int32 Accumulator[4] = {0, 0, 0, 0};
			int32 Count = 0;
			for (int32 OffsetY = 0; OffsetY < 2; ++OffsetY)
			{
				for (int32 OffsetX = 0; OffsetX < 2; ++OffsetX)
				{
					const int32 SampleX = FMath::Min(X * 2 + OffsetX, SourceWidth - 1);
					const int32 SampleY = FMath::Min(Y * 2 + OffsetY, SourceHeight - 1);
					const uint8* Pixel = Source.GetData() + (SampleY * SourceWidth + SampleX) * 4;
					for (int32 Channel = 0; Channel < 4; ++Channel)
					{
						Accumulator[Channel] += Pixel[Channel];
					}
					++Count;
				}
			}
			uint8* Out = Dest.GetData() + (Y * DestWidth + X) * 4;
			for (int32 Channel = 0; Channel < 4; ++Channel)
			{
				Out[Channel] = static_cast<uint8>(Accumulator[Channel] / Count);
			}
		}
	}
}

uint8 Quantize(const float Value)
{
	return static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Value * 255.f), 0, 255));
}

void Renormalize(FImage& Image)
{
	const FImageView View = Image;
	FLinearColor* Pixels = static_cast<FLinearColor*>(View.RawData);
	const int32 Count = Image.SizeX * Image.SizeY;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		FVector Normal(Pixels[Index].R * 2.f - 1.f, Pixels[Index].G * 2.f - 1.f, Pixels[Index].B * 2.f - 1.f);
		if (!Normal.Normalize())
		{
			Normal = FVector(0.f, 0.f, 1.f);
		}
		Pixels[Index].R = Normal.X * 0.5f + 0.5f;
		Pixels[Index].G = Normal.Y * 0.5f + 0.5f;
		Pixels[Index].B = Normal.Z * 0.5f + 0.5f;
		Pixels[Index].A = 1.f;
	}
}

TArray<uint8> QuantizeImage(const FImage& Image)
{
	const FImageView View = Image;
	const FLinearColor* Pixels = static_cast<const FLinearColor*>(View.RawData);
	TArray<uint8> Bytes;
	const int32 Count = Image.SizeX * Image.SizeY;
	Bytes.SetNumUninitialized(Count * 4);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		Bytes[Index * 4 + 0] = Quantize(Pixels[Index].R);
		Bytes[Index * 4 + 1] = Quantize(Pixels[Index].G);
		Bytes[Index * 4 + 2] = Quantize(Pixels[Index].B);
		Bytes[Index * 4 + 3] = Quantize(Pixels[Index].A);
	}
	return Bytes;
}

void DownsampleNormal(const FImage& Source, FImage& Dest)
{
	Dest.Init(FMath::Max(1, Source.SizeX / 2), FMath::Max(1, Source.SizeY / 2), ERawImageFormat::RGBA32F, EGammaSpace::Linear);
	const FImageView SourceView = Source;
	const FImageView DestView = Dest;
	const FLinearColor* In = static_cast<const FLinearColor*>(SourceView.RawData);
	FLinearColor* Out = static_cast<FLinearColor*>(DestView.RawData);
	for (int32 Y = 0; Y < Dest.SizeY; ++Y)
	{
		for (int32 X = 0; X < Dest.SizeX; ++X)
		{
			FVector Accumulator = FVector::ZeroVector;
			int32 Count = 0;
			for (int32 OffsetY = 0; OffsetY < 2; ++OffsetY)
			{
				for (int32 OffsetX = 0; OffsetX < 2; ++OffsetX)
				{
					const int32 SampleX = FMath::Min(X * 2 + OffsetX, Source.SizeX - 1);
					const int32 SampleY = FMath::Min(Y * 2 + OffsetY, Source.SizeY - 1);
					const FLinearColor& Pixel = In[SampleY * Source.SizeX + SampleX];
					Accumulator += FVector(Pixel.R * 2.f - 1.f, Pixel.G * 2.f - 1.f, Pixel.B * 2.f - 1.f);
					++Count;
				}
			}
			Accumulator /= static_cast<double>(Count);
			if (!Accumulator.Normalize())
			{
				Accumulator = FVector(0.f, 0.f, 1.f);
			}
			FLinearColor& Pixel = Out[Y * Dest.SizeX + X];
			Pixel.R = Accumulator.X * 0.5f + 0.5f;
			Pixel.G = Accumulator.Y * 0.5f + 0.5f;
			Pixel.B = Accumulator.Z * 0.5f + 0.5f;
			Pixel.A = 1.f;
		}
	}
}

TArray<uint8> SwizzleBgra(const FImage& Image)
{
	const FImageView View = Image;
	const uint8* Source = static_cast<const uint8*>(View.RawData);
	const int32 Count = Image.SizeX * Image.SizeY;
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(Count * 4);
	for (int32 Index = 0; Index < Count; ++Index)
	{
		Bytes[Index * 4 + 0] = Source[Index * 4 + 2];
		Bytes[Index * 4 + 1] = Source[Index * 4 + 1];
		Bytes[Index * 4 + 2] = Source[Index * 4 + 0];
		Bytes[Index * 4 + 3] = Source[Index * 4 + 3];
	}
	return Bytes;
}

bool HasMeaningfulAlpha(const TArray<uint8>& Rgba)
{
	for (int32 Index = 3; Index < Rgba.Num(); Index += 4)
	{
		if (Rgba[Index] != 255)
		{
			return true;
		}
	}
	return false;
}

bool BuildMips(TArray<uint8> Base, const int32 Width, const int32 Height, const bool bNormal, TArray<TArray<uint8>>& OutMips, FString& Error)
{
	if (bNormal)
	{
		return false;
	}
	OutMips.Reset();
	OutMips.Add(MoveTemp(Base));
	int32 MipWidth = Width;
	int32 MipHeight = Height;
	const int32 Limit = MipLimit(Width, Height);
	while (OutMips.Num() < Limit)
	{
		TArray<uint8> Next;
		int32 NextWidth = 0;
		int32 NextHeight = 0;
		DownsampleRGBA8(OutMips.Last(), MipWidth, MipHeight, Next, NextWidth, NextHeight);
		OutMips.Add(MoveTemp(Next));
		MipWidth = NextWidth;
		MipHeight = NextHeight;
	}
	Error.Reset();
	return true;
}

bool PrepareRequest(UNTCTextureSet* TextureSet, FNTCCompressRequest& Request, FString& Signature, FString& Error)
{
	int32 TargetWidth = 0;
	int32 TargetHeight = 0;
	for (const FNTCChannelSlot& Slot : TextureSet->Channels)
	{
		if (!Slot.Source)
		{
			continue;
		}
		if (Slot.Source->VirtualTextureStreaming)
		{
			Error = FString::Printf(TEXT("%s uses Virtual Texture Streaming. v1 On-Load decodes regular UTexture2D and cannot bind to VT samplers."), *Slot.Source->GetName());
			return false;
		}
		if (Slot.Source->Source.GetNumMips() <= 0 || Slot.Source->Source.GetSizeX() <= 0)
		{
			Error = FString::Printf(TEXT("%s has no CPU-readable source. Render targets and procedural textures cannot be trained."), *Slot.Source->GetName());
			return false;
		}
		TargetWidth = AlignDim(Slot.Source->Source.GetSizeX());
		TargetHeight = AlignDim(Slot.Source->Source.GetSizeY());
		break;
	}
	if (TargetWidth <= 0 || TargetHeight <= 0)
	{
		Error = TEXT("No source textures are assigned.");
		return false;
	}

	TArray<FNTCSignatureSlot> SignatureSlots;
	int32 TotalChannels = 0;
	Request = FNTCCompressRequest();
	Request.Width = TargetWidth;
	Request.Height = TargetHeight;
	Request.Mips = MipLimit(TargetWidth, TargetHeight);
	Request.BitsPerPixel = TextureSet->BitsPerPixel;
	Request.TrainingSteps = TextureSet->TrainingSteps;

	for (int32 SlotIndex = 0; SlotIndex < TextureSet->Channels.Num(); ++SlotIndex)
	{
		const FNTCChannelSlot& Slot = TextureSet->Channels[SlotIndex];
		if (!Slot.Source)
		{
			continue;
		}
		if (Slot.Source->VirtualTextureStreaming)
		{
			Error = FString::Printf(TEXT("%s uses Virtual Texture Streaming. v1 On-Load decodes regular UTexture2D and cannot bind to VT samplers."), *Slot.Source->GetName());
			return false;
		}
		if (Slot.Source->Source.GetNumMips() <= 0 || Slot.Source->Source.GetSizeX() <= 0)
		{
			Error = FString::Printf(TEXT("%s has no CPU-readable source."), *Slot.Source->GetName());
			return false;
		}

		FImage SourceImage;
		if (!Slot.Source->Source.GetMipImage(SourceImage, 0))
		{
			Error = FString::Printf(TEXT("Failed to read %s."), *Slot.Source->GetName());
			return false;
		}

		FNTCCompressChannel Channel;
		Channel.Name = TextureSet->GetChannelKeyForSlot(SlotIndex);
		Channel.bSRGB = NTCIsSRGB(Slot.Semantic);
		Channel.BcFormat = static_cast<int32>(NTCBlockFormat(Slot.Semantic));

		if (Slot.Semantic == ENTCChannelSemantic::Normal)
		{
			FImage Linear;
			SourceImage.CopyTo(Linear, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
			if (Linear.SizeX != TargetWidth || Linear.SizeY != TargetHeight)
			{
				FImage Resized;
				FImageCore::ResizeImageAllocDest(Linear, Resized, TargetWidth, TargetHeight, ERawImageFormat::RGBA32F, EGammaSpace::Linear);
				Linear = MoveTemp(Resized);
			}
			Renormalize(Linear);
			FImage Mip = Linear;
			const int32 Limit = Request.Mips;
			for (int32 MipIndex = 0; MipIndex < Limit; ++MipIndex)
			{
				Channel.MipRGBA8.Add(QuantizeImage(Mip));
				if (MipIndex + 1 == Limit)
				{
					break;
				}
				FImage Next;
				DownsampleNormal(Mip, Next);
				Mip = MoveTemp(Next);
			}
			Channel.NumChannels = 3;
		}
		else
		{
			const EGammaSpace Gamma = Channel.bSRGB ? EGammaSpace::sRGB : EGammaSpace::Linear;
			FImage Converted;
			SourceImage.CopyTo(Converted, ERawImageFormat::BGRA8, Gamma);
			if (Converted.SizeX != TargetWidth || Converted.SizeY != TargetHeight)
			{
				FImage Resized;
				FImageCore::ResizeImageAllocDest(Converted, Resized, TargetWidth, TargetHeight, ERawImageFormat::BGRA8, Gamma);
				Converted = MoveTemp(Resized);
			}
			TArray<uint8> Base = SwizzleBgra(Converted);
			const bool bCheckAlpha = Slot.Semantic == ENTCChannelSemantic::Albedo || Slot.Semantic == ENTCChannelSemantic::ColorSRGB;
			const bool bAlpha = bCheckAlpha && HasMeaningfulAlpha(Base);
			Channel.NumChannels = NTCChannelCount(Slot.Semantic, bAlpha);
			if (!BuildMips(MoveTemp(Base), TargetWidth, TargetHeight, false, Channel.MipRGBA8, Error))
			{
				return false;
			}
		}

		TotalChannels += Channel.NumChannels;
		FNTCSignatureSlot SignatureSlot;
		SignatureSlot.SemanticKey = Channel.Name;
		SignatureSlot.AssetPath = Slot.Source->GetPathName();
		SignatureSlot.Width = Slot.Source->Source.GetSizeX();
		SignatureSlot.Height = Slot.Source->Source.GetSizeY();
		SignatureSlots.Add(SignatureSlot);
		Request.Channels.Add(MoveTemp(Channel));
	}

	if (TotalChannels <= 0 || TotalChannels > 16)
	{
		Error = FString::Printf(TEXT("Channel count must be 1..16, got %d."), TotalChannels);
		return false;
	}
	Signature = NTCBuildSourceSignature(Request.BitsPerPixel, Request.TrainingSteps, NTCGetLibraryVersion(), SignatureSlots);
	return true;
}

void WarnIfPayloadInflated(const UNTCTextureSet* Set, const int64 PayloadBytes)
{
	if (!Set || PayloadBytes <= 0)
	{
		return;
	}
	const UNTCDeveloperSettings* Settings = GetDefault<UNTCDeveloperSettings>();
	const double PackagedRatio = Settings ? static_cast<double>(Settings->EstimatedBcnPackagedRatio) : 0.66;
	TSet<const UTexture2D*> Seen;
	double EstBcnBytes = 0.0;
	for (const FNTCChannelSlot& Slot : Set->Channels)
	{
		if (!Slot.Source || Seen.Contains(Slot.Source))
		{
			continue;
		}
		Seen.Add(Slot.Source);
		const int32 W = AlignDim(Slot.Source->Source.GetSizeX());
		const int32 H = AlignDim(Slot.Source->Source.GetSizeY());
		double Bpp = (Slot.Semantic == ENTCChannelSemantic::Normal || Slot.Semantic == ENTCChannelSemantic::LinearRGBA) ? 8.0 : 4.0;
		if (const FTexturePlatformData* PlatformData = Slot.Source->GetPlatformData())
		{
			if (PlatformData->PixelFormat == PF_DXT5 || PlatformData->PixelFormat == PF_BC5 || PlatformData->PixelFormat == PF_BC6H || PlatformData->PixelFormat == PF_BC7)
			{
				Bpp = 8.0;
			}
			else if (PlatformData->PixelFormat == PF_DXT1 || PlatformData->PixelFormat == PF_BC4)
			{
				Bpp = 4.0;
			}
		}
		EstBcnBytes += static_cast<double>(W) * static_cast<double>(H) * (4.0 / 3.0) * (Bpp / 8.0) * PackagedRatio;
	}
	if (EstBcnBytes > 0.0 && static_cast<double>(PayloadBytes) >= EstBcnBytes)
	{
		UE_LOG(LogNTC, Warning,
			TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress payload (%.2f MB) is not smaller than estimated packaged BCn (%.2f MB); consider excluding this set or lowering BitsPerPixel."),
			*Set->GetName(),
			static_cast<double>(PayloadBytes) / (1024.0 * 1024.0),
			EstBcnBytes / (1024.0 * 1024.0));
	}
}

void StartCompress(UNTCTextureSet* TextureSet)
{
	FNTCCompressRequest Request;
	FString Signature;
	FString Error;
	if (!PrepareRequest(TextureSet, Request, Signature, Error))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress %s"), *TextureSet->GetName(), *Error);
		return;
	}
	if (Signature == TextureSet->SourceSignature && TextureSet->GetPayloadSize() > 0)
	{
		UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress signature unchanged, skipped"), *TextureSet->GetName());
		return;
	}

	if (const TSharedPtr<TAtomic<bool>>* Existing = GCancelFlags.Find(TextureSet))
	{
		(*Existing)->Store(true);
	}
	TSharedPtr<TAtomic<bool>> Cancel = MakeShared<TAtomic<bool>>();
	Cancel->Store(false);
	GCancelFlags.Add(TextureSet, Cancel);
	TSharedPtr<FLiveProgress> Progress = MakeShared<FLiveProgress>();
	GProgress.Add(TextureSet, Progress);

	TWeakObjectPtr<UNTCTextureSet> WeakSet = TextureSet;
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress started %dx%d steps=%d"), *TextureSet->GetName(), Request.Width, Request.Height, Request.TrainingSteps);

	AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, [WeakSet, Request = MoveTemp(Request), Cancel, Progress, Signature]() mutable
	{
		TArray<uint8> Bytes;
		FString CompressError;
		float ActualBpp = 0.f;
		const bool bOk = NTCCompressTextureSet(
			Request,
			[Progress](const FNTCCompressProgress& Reported)
			{
				FScopeLock Lock(&Progress->Lock);
				Progress->Step = Reported.Step;
				Progress->Total = Reported.Total;
				Progress->Loss = Reported.Loss;
			},
			Cancel.Get(),
			Bytes,
			ActualBpp,
			CompressError);

		AsyncTask(ENamedThreads::GameThread, [WeakSet, Cancel, Progress, bOk, Bytes = MoveTemp(Bytes), CompressError, Signature, ActualBpp]() mutable
		{
			if (const TSharedPtr<FLiveProgress>* Current = GProgress.Find(WeakSet))
			{
				if (*Current == Progress)
				{
					GProgress.Remove(WeakSet);
				}
			}
			UNTCTextureSet* Set = WeakSet.Get();
			if (!Set || Cancel->Load())
			{
				if (Set)
				{
					UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress cancelled"), *Set->GetName());
				}
			}
			else if (!bOk)
			{
				UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress %s"), *Set->GetName(), *CompressError);
			}
			else
			{
				Set->SetCompressedPayload(Bytes, Signature, ActualBpp);
				Set->MarkPackageDirty();
				UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress saved %d bytes, actual bpp %.3f"), *Set->GetName(), Bytes.Num(), ActualBpp);
				WarnIfPayloadInflated(Set, Bytes.Num());
			}
			PumpQueue();
		});
	});
}

bool TickPending(float)
{
	const double Now = FPlatformTime::Seconds();
	TArray<TWeakObjectPtr<UNTCTextureSet>> Due;
	for (const TPair<TWeakObjectPtr<UNTCTextureSet>, double>& Pair : GPending)
	{
		if (Pair.Value <= Now)
		{
			Due.Add(Pair.Key);
		}
	}
	for (const TWeakObjectPtr<UNTCTextureSet>& Key : Due)
	{
		GPending.Remove(Key);
		if (UNTCTextureSet* TextureSet = Key.Get())
		{
			StartCompress(TextureSet);
		}
	}

	if (Now - GLastProgressPublish >= 0.25)
	{
		GLastProgressPublish = Now;
		for (const TPair<TWeakObjectPtr<UNTCTextureSet>, TSharedPtr<FLiveProgress>>& Pair : GProgress)
		{
			UNTCTextureSet* TextureSet = Pair.Key.Get();
			if (!TextureSet || !Pair.Value)
			{
				continue;
			}
			FScopeLock Lock(&Pair.Value->Lock);
			TextureSet->TrainingStep = Pair.Value->Step;
			TextureSet->TrainingStepTotal = Pair.Value->Total;
			TextureSet->TrainingLoss = Pair.Value->Loss;
		}
	}
	return true;
}

void PumpQueue()
{
	while (GProgress.Num() == 0 && GCompressQueue.Num() > 0)
	{
		UNTCTextureSet* Next = GCompressQueue[0].Get();
		GCompressQueue.RemoveAt(0);
		if (!Next)
		{
			continue;
		}
		StartCompress(Next);
	}
}

} // namespace

void NTCEditor_Compress(UNTCTextureSet* TextureSet, const bool bDebounced)
{
	if (!TextureSet)
	{
		return;
	}
	if (!bDebounced)
	{
		GPending.Remove(TextureSet);
		StartCompress(TextureSet);
		return;
	}
	GPending.Add(TextureSet, FPlatformTime::Seconds() + 0.8);
}

void NTCEditor_EnqueueCompress(UNTCTextureSet* TextureSet)
{
	if (!TextureSet)
	{
		return;
	}
	GCompressQueue.AddUnique(TextureSet);
	PumpQueue();
}

bool NTCEditor_CompressSync(UNTCTextureSet* TextureSet, FString& OutError)
{
	if (!TextureSet)
	{
		OutError = TEXT("TextureSet is null.");
		return false;
	}
	FNTCCompressRequest Request;
	FString Signature;
	if (!PrepareRequest(TextureSet, Request, Signature, OutError))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress %s"), *TextureSet->GetName(), *OutError);
		return false;
	}
	if (Signature == TextureSet->SourceSignature && TextureSet->GetPayloadSize() > 0)
	{
		UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress signature unchanged, skipped"), *TextureSet->GetName());
		OutError.Reset();
		return true;
	}

	TArray<uint8> Bytes;
	float ActualBpp = 0.f;
	if (!NTCCompressTextureSet(Request, nullptr, nullptr, Bytes, ActualBpp, OutError))
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress %s"), *TextureSet->GetName(), *OutError);
		return false;
	}
	TextureSet->SetCompressedPayload(Bytes, Signature, ActualBpp);
	TextureSet->MarkPackageDirty();
	UE_LOG(LogNTC, Display, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress saved %d bytes, actual bpp %.3f"),
		*TextureSet->GetName(), Bytes.Num(), ActualBpp);
	WarnIfPayloadInflated(TextureSet, Bytes.Num());
	OutError.Reset();
	return true;
}

void NTCEditor_Cancel(UNTCTextureSet* TextureSet)
{
	GPending.Remove(TextureSet);
	GProgress.Remove(TextureSet);
	if (const TSharedPtr<TAtomic<bool>>* Cancel = GCancelFlags.Find(TextureSet))
	{
		(*Cancel)->Store(true);
	}
	PumpQueue();
}

void NTCEditor_StartTicker()
{
	if (!GTicker.IsValid())
	{
		GTicker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickPending), 0.1f);
	}
}

void NTCEditor_StopTicker()
{
	if (GTicker.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(GTicker);
		GTicker.Reset();
	}
	GPending.Reset();
	GProgress.Reset();
	GCompressQueue.Reset();
}
