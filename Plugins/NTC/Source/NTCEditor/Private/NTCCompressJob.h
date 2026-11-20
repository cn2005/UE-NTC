#pragma once

class UNTCTextureSet;

void NTCEditor_Compress(UNTCTextureSet* TextureSet, bool bDebounced);
void NTCEditor_EnqueueCompress(UNTCTextureSet* TextureSet);
void NTCEditor_Cancel(UNTCTextureSet* TextureSet);
void NTCEditor_StartTicker();
void NTCEditor_StopTicker();
