// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "Materials/MaterialLayersFunctions.h"
#include "NTCSemantic.h"

struct FNTCVTBatchPlanConfig
{
	int32 MaxChannelsPerSet = 16;
	int32 MaxSlotsPerSet = 8;
	int32 MinChannelsPerSet = 3;
	int32 MinTextureDimension = 512;
};

struct FNTCVTMaterialSlotCandidate
{
	FString MaterialPath;
	FName ParameterName;
	EMaterialParameterAssociation Association = GlobalParameter;
	int32 LayerIndex = INDEX_NONE;
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;
	int32 ChannelCount = 3;
	FString TexturePath;
	int32 Width = 0;
	int32 Height = 0;
};

struct FNTCVTPlannedSetSlot
{
	ENTCChannelSemantic Semantic = ENTCChannelSemantic::Albedo;
	FName PreferredParameterName;
	EMaterialParameterAssociation PreferredAssociation = GlobalParameter;
	int32 PreferredLayerIndex = INDEX_NONE;
	FString TexturePath;
	int32 ChannelCount = 3;
};

struct FNTCVTPlannedSet
{
	FString CanonicalKey;
	FString SuggestedName;
	int32 Width = 0;
	int32 Height = 0;
	int32 TotalChannels = 0;
	TArray<FNTCVTPlannedSetSlot> Slots;
};

struct FNTCVTPlannedMaterialOverride
{
	FString MaterialPath;
	FName ParameterName;
	EMaterialParameterAssociation Association = GlobalParameter;
	int32 LayerIndex = INDEX_NONE;
	int32 PlannedSetIndex = INDEX_NONE;
	int32 SlotIndex = INDEX_NONE;
};

struct FNTCVTBatchPlanResult
{
	TArray<FNTCVTPlannedSet> PlannedSets;
	TArray<FNTCVTPlannedMaterialOverride> MaterialOverrides;
	int32 EligibleMaterials = 0;
	int32 MatchedSlots = 0;
	int32 UniqueSourceTextures = 0;
	int32 SplitChunks = 0;
	int32 SkippedSmallSlots = 0;
	int32 SkippedLowBenefitChunks = 0;
};

/**
 * 方案 A 批量接入纯数据分桶规划器（零 UObject/AssetRegistry 依赖，可独立单测）：
 * - 过滤低于 MinTextureDimension 的占位小图；
 * - 按材质内同分辨率（W×H）分桶，并在超过 MaxChannelsPerSet(16) 或 MaxSlotsPerSet(8) 时自动拆分为多个子 Set；
 * - 按 (Semantic, TexturePath) 规范键跨材质去重复用，支持不同材质使用不同参数名绑定同一套源 VT。
 */
class FNTCVTBatchPlanner
{
public:
	static FNTCVTBatchPlanResult BuildPlan(
		const TArray<FNTCVTMaterialSlotCandidate>& Candidates,
		const FNTCVTBatchPlanConfig& Config);
};
