#include "NTCEditorBridge.h"

#include "NTCLog.h"
#include "NTCTextureSet.h"

namespace
{
FNTCCompressHandler GCompressHandler;
FNTCCancelHandler GCancelHandler;
}

void NTC_SetCompressHandler(FNTCCompressHandler Handler)
{
	GCompressHandler = MoveTemp(Handler);
}

void NTC_RequestCompress(UNTCTextureSet* TextureSet, const bool bDebounced)
{
	if (!TextureSet)
	{
		return;
	}
	if (!GCompressHandler)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress NTCEditor is not loaded"), *TextureSet->GetName());
		return;
	}
	GCompressHandler(TextureSet, bDebounced);
}

void NTC_SetCancelHandler(FNTCCancelHandler Handler)
{
	GCancelHandler = MoveTemp(Handler);
}

void NTC_RequestCancelCompress(UNTCTextureSet* TextureSet)
{
	if (!TextureSet)
	{
		return;
	}
	if (!GCancelHandler)
	{
		UE_LOG(LogNTC, Error, TEXT("Mode=OnLoad Asset=%s API=CUDA Phase=Compress NTCEditor is not loaded"), *TextureSet->GetName());
		return;
	}
	GCancelHandler(TextureSet);
}
