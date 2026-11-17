#pragma once

#include "CoreMinimal.h"

class UNTCTextureSet;

/**
 * 训练读的是编辑器里的源贴图像素，所以实现放在 NTCEditor。
 * Runtime 模块只保留这个钩子，避免 Runtime 去依赖 UnrealEd。
 * bDebounced 为真时由编辑器等 0.8 秒，连续改槽位只训一次。
 */
using FNTCCompressHandler = TFunction<void(UNTCTextureSet* TextureSet, bool bDebounced)>;

NTC_API void NTC_SetCompressHandler(FNTCCompressHandler Handler);
NTC_API void NTC_RequestCompress(UNTCTextureSet* TextureSet, bool bDebounced);
NTC_API void NTC_RequestCancelCompress(UNTCTextureSet* TextureSet);

using FNTCCancelHandler = TFunction<void(UNTCTextureSet* TextureSet)>;
NTC_API void NTC_SetCancelHandler(FNTCCancelHandler Handler);
