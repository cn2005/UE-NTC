#pragma once

#include "CoreMinimal.h"
#include "Templates/Atomic.h"

struct FNTCCompressChannel
{
	FString Name;
	int32 NumChannels = 0;
	bool bSRGB = false;
	int32 BcFormat = 7;
	/** 每级一张 RGBA8，mip 0 在前。宽度可以比像素宽，行距是 Width * 4。 */
	TArray<TArray<uint8>> MipRGBA8;
};

struct FNTCCompressRequest
{
	int32 Width = 0;
	int32 Height = 0;
	int32 Mips = 1;
	float BitsPerPixel = 5.f;
	int32 TrainingSteps = 20000;
	TArray<FNTCCompressChannel> Channels;
};

struct FNTCCompressProgress
{
	int32 Step = 0;
	int32 Total = 0;
	float Loss = 0.f;
};

/**
 * 编辑器训练入口。没装 LibNTC 时返回 false，不抛异常。
 * OnProgress 在训练线程上调用，里面不能碰 UObject。
 * Cancel 置位后，当前这一轮 100 步结束就停。
 */
NTC_API bool NTCCompressTextureSet(
	const FNTCCompressRequest& Request,
	TFunction<void(const FNTCCompressProgress&)> OnProgress,
	const TAtomic<bool>* Cancel,
	TArray<uint8>& OutFileBytes,
	float& OutActualBitsPerPixel,
	FString& OutError);

/** 已加载的 libntc 版本。库不在时是 "missing"，签名会因此和装了 SDK 的机器不同。 */
NTC_API FString NTCGetLibraryVersion();

/** 库已加载且 D3D12 设备能建起来。失败原因写进 OutError，不在这里崩。 */
NTC_API bool NTCPrepareRuntime(FString& OutError);
