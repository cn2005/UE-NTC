#pragma once

#include "CoreMinimal.h"

class UNTCTextureSet;

void NTCEditor_Compress(UNTCTextureSet* TextureSet, bool bDebounced);
void NTCEditor_EnqueueCompress(UNTCTextureSet* TextureSet);
bool NTCEditor_CompressSync(UNTCTextureSet* TextureSet, FString& OutError);
void NTCEditor_Cancel(UNTCTextureSet* TextureSet);
void NTCEditor_StartTicker();
void NTCEditor_StopTicker();
