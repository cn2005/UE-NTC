// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"

/**
 * 单个 Latent Subresource（Mip + ArraySlice）解压后的 CPU 像素数据（BGRA4，每像素 2 字节）。
 */
struct FNTCVTLatentSlice
{
	int32 MipLevel = 0;
	int32 ArrayLayer = 0;
	int32 Width = 0;
	int32 Height = 0;
	int32 RowPitch = 0;
	TArray<uint8> Bytes;
};

/**
 * 与 NtcTextureSetConstants 二进制等价的 UE 侧数据，避免在头文件暴露 LibNTC 宏。
 */
struct FNTCVTShaderConstants
{
	FIntVector4 ColorMips[16];
	FIntVector4 NetworkWeightOffsets = FIntVector4::ZeroValue;
	FIntVector4 NetworkBiasOffsets = FIntVector4::ZeroValue;
	FIntVector4 NetworkScaleOffsets = FIntVector4::ZeroValue;
	int32 ImageWidth = 0;
	int32 ImageHeight = 0;
	int32 ImageMips = 1;
	uint32 ValidChannelMask = 0;
	uint32 ChannelColorSpaces = 0;
};

struct FNTCVTTextureSlotMeta
{
	FString Name;
	int32 FirstChannel = 0;
	int32 NumChannels = 0;
	bool bSRGB = false;
};

/**
 * 从 .ntc 载荷解析出的完整 GPU 上传包（不建第二个 D3D12 设备，纯 CPU 解析）。
 */
struct FNTCVTParsedPayload
{
	int32 ImageWidth = 0;
	int32 ImageHeight = 0;
	int32 ImageMips = 1;

	int32 LatentWidth = 0;
	int32 LatentHeight = 0;
	int32 LatentMipLevels = 1;
	int32 LatentArraySize = 1;
	/** 本次初始解压的起始 Latent Mip（0 表示全量解压；>0 表示仅粗层常驻）。 */
	int32 InitialResidentStartMip = 0;

	FNTCVTShaderConstants Constants;
	TArray<uint8> WeightsBytes;
	TArray<FNTCVTLatentSlice> LatentSlices;
	TArray<FNTCVTTextureSlotMeta> Slots;
};

/**
 * 纯 CPU（GraphicsAPI::None + DisableCudaDevice）解析 .ntc 载荷：
 * - 提取 NtcTextureSetConstants、INT8 MLP Weights 与槽位元数据；
 * - MaxCoarseMipsToDecompress == 0 表示全量解压；> 0 表示仅解压最粗的 N 级 Latent（单次解析，零重复打开）。
 */
bool NTCVTLoadPayloadForGPU(
	const TArray<uint8>& PayloadBytes,
	FNTCVTParsedPayload& OutPayload,
	FString& OutError,
	int32 MaxCoarseMipsToDecompress = 0);

/**
 * 线程安全纯 CPU 按需解压单个 neuralMip 的全部 ArrayLayer（供后台线程池调用，绝不触碰 RHI）。
 */
bool NTCVTDecompressLatentMip(
	const TArray<uint8>& PayloadBytes,
	int32 TargetLatentMip,
	TArray<FNTCVTLatentSlice>& OutSlices,
	FString& OutError);
