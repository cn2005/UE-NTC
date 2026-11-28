// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTLayerLayout.h"

EPixelFormat FNTCVTLayerLayout::ResolvePhysicalPoolFormat(int32 NumChannels, bool bIsNormalSemantic, bool bUseBlockCompression)
{
	if (!bUseBlockCompression)
	{
		return PF_B8G8R8A8;
	}
	if (NumChannels <= 1)
	{
		return PF_BC4;
	}
	if (bIsNormalSemantic || NumChannels == 2)
	{
		return PF_BC5;
	}
	return PF_BC7;
}

EPixelFormat FNTCVTLayerLayout::ResolveBlockAliasUAVFormat(EPixelFormat CompressedFormat)
{
	switch (CompressedFormat)
	{
	case PF_BC4:
	case PF_DXT1:
		return PF_R32G32_UINT;
	case PF_BC5:
	case PF_BC7:
	case PF_DXT5:
	case PF_BC6H:
		return PF_R32G32B32A32_UINT;
	default:
		return PF_Unknown;
	}
}

bool FNTCVTLayerLayout::Is64BitBlockFormat(EPixelFormat CompressedFormat)
{
	return ResolveBlockAliasUAVFormat(CompressedFormat) == PF_R32G32_UINT;
}

uint8 FNTCVTLayerLayout::ClampLayerMask(int32 NumLayers, uint8 RequestedMask)
{
	const int32 Clamped = FMath::Clamp(NumLayers, 0, MaxLayersPerProducer);
	if (Clamped <= 0)
	{
		return 0u;
	}
	if (Clamped >= 8)
	{
		return RequestedMask;
	}
	const uint8 ValidMask = static_cast<uint8>((1u << Clamped) - 1u);
	return static_cast<uint8>(RequestedMask & ValidMask);
}
