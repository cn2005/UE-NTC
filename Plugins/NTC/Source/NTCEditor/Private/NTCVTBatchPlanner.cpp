// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTBatchPlanner.h"

namespace
{
FString ExtractAssetShortName(const FString& ObjectPath)
{
	int32 DotIdx = INDEX_NONE;
	if (ObjectPath.FindLastChar(TEXT('.'), DotIdx) && DotIdx + 1 < ObjectPath.Len())
	{
		return ObjectPath.Mid(DotIdx + 1);
	}
	int32 SlashIdx = INDEX_NONE;
	if (ObjectPath.FindLastChar(TEXT('/'), SlashIdx) && SlashIdx + 1 < ObjectPath.Len())
	{
		return ObjectPath.Mid(SlashIdx + 1);
	}
	return ObjectPath;
}

FString BuildCanonicalKey(const TArray<const FNTCVTMaterialSlotCandidate*>& SortedChunk)
{
	FString Key;
	for (const FNTCVTMaterialSlotCandidate* Slot : SortedChunk)
	{
		Key += FString::Printf(TEXT("%d:%s;"), static_cast<int32>(Slot->Semantic), *Slot->TexturePath);
	}
	return Key;
}
} // namespace

FNTCVTBatchPlanResult FNTCVTBatchPlanner::BuildPlan(
	const TArray<FNTCVTMaterialSlotCandidate>& Candidates,
	const FNTCVTBatchPlanConfig& Config)
{
	FNTCVTBatchPlanResult Result;
	const int32 MaxChannels = FMath::Max(1, Config.MaxChannelsPerSet);
	const int32 MaxSlots = FMath::Max(1, Config.MaxSlotsPerSet);
	const int32 MinChannels = FMath::Max(1, Config.MinChannelsPerSet);
	const int32 MinDim = FMath::Max(1, Config.MinTextureDimension);

	// 1. 按材质分组并过滤过小占位图。
	TMap<FString, TArray<const FNTCVTMaterialSlotCandidate*>> ByMaterial;
	for (const FNTCVTMaterialSlotCandidate& Candidate : Candidates)
	{
		if (Candidate.Width < MinDim || Candidate.Height < MinDim || Candidate.ChannelCount <= 0 || Candidate.TexturePath.IsEmpty())
		{
			++Result.SkippedSmallSlots;
			continue;
		}
		if (Candidate.ChannelCount > MaxChannels)
		{
			++Result.SkippedLowBenefitChunks;
			continue;
		}
		ByMaterial.FindOrAdd(Candidate.MaterialPath).Add(&Candidate);
	}

	// 按材质路径排序，保证规划结果与 Set 命名跨次运行完全确定。
	TArray<FString> SortedMaterialPaths;
	ByMaterial.GetKeys(SortedMaterialPaths);
	SortedMaterialPaths.Sort();

	TMap<FString, int32> KeyToSetIndex;
	TSet<FString> EligibleMaterialSet;
	TSet<FString> UniqueTextures;

	for (const FString& MatPath : SortedMaterialPaths)
	{
		const TArray<const FNTCVTMaterialSlotCandidate*>& MatSlots = ByMaterial[MatPath];

		// 2. 材质内按分辨率 (Width, Height) 分桶（LibNTC 要求同一 TextureSet 同尺寸）。
		TMap<FIntPoint, TArray<const FNTCVTMaterialSlotCandidate*>> ByResolution;
		for (const FNTCVTMaterialSlotCandidate* Slot : MatSlots)
		{
			ByResolution.FindOrAdd(FIntPoint(Slot->Width, Slot->Height)).Add(Slot);
		}

		TArray<FIntPoint> SortedResolutions;
		ByResolution.GetKeys(SortedResolutions);
		SortedResolutions.Sort([](const FIntPoint& A, const FIntPoint& B)
		{
			if (A.X != B.X)
			{
				return A.X > B.X;
			}
			return A.Y > B.Y;
		});

		const FString MatShortName = ExtractAssetShortName(MatPath);

		for (const FIntPoint& Res : SortedResolutions)
		{
			TArray<const FNTCVTMaterialSlotCandidate*> Group = ByResolution[Res];
			// 优先按材质层域与层索引聚类，保证多层混合材质（如 M_Walls）同一层的 BaseColor/Normal/ORM 落在同一 Set。
			Group.Sort([](const FNTCVTMaterialSlotCandidate& A, const FNTCVTMaterialSlotCandidate& B)
			{
				if (A.Association != B.Association)
				{
					return static_cast<int32>(A.Association) < static_cast<int32>(B.Association);
				}
				if (A.LayerIndex != B.LayerIndex)
				{
					return A.LayerIndex < B.LayerIndex;
				}
				if (A.Semantic != B.Semantic)
				{
					return static_cast<int32>(A.Semantic) < static_cast<int32>(B.Semantic);
				}
				if (A.ParameterName != B.ParameterName)
				{
					return A.ParameterName.LexicalLess(B.ParameterName);
				}
				return A.TexturePath < B.TexturePath;
			});

			// 3. 贪心切块：受 MaxChannels(16) 与 MaxSlots(8) 约束，超限时自动拆分为多个子 Chunk。
			TArray<TArray<const FNTCVTMaterialSlotCandidate*>> Chunks;
			TArray<const FNTCVTMaterialSlotCandidate*> CurrentChunk;
			int32 CurrentChannels = 0;

			for (const FNTCVTMaterialSlotCandidate* Slot : Group)
			{
				const bool bExceedsChannels = CurrentChannels + Slot->ChannelCount > MaxChannels;
				const bool bExceedsSlots = CurrentChunk.Num() >= MaxSlots;
				if (!CurrentChunk.IsEmpty() && (bExceedsChannels || bExceedsSlots))
				{
					Chunks.Add(MoveTemp(CurrentChunk));
					CurrentChunk.Reset();
					CurrentChannels = 0;
				}
				CurrentChunk.Add(Slot);
				CurrentChannels += Slot->ChannelCount;
			}
			if (!CurrentChunk.IsEmpty())
			{
				Chunks.Add(MoveTemp(CurrentChunk));
			}

			if (Chunks.Num() > 1)
			{
				Result.SplitChunks += (Chunks.Num() - 1);
			}

			// 4. 对每个有效 Chunk 做规范化去重与槽位映射。
			for (int32 ChunkIdx = 0; ChunkIdx < Chunks.Num(); ++ChunkIdx)
			{
				TArray<const FNTCVTMaterialSlotCandidate*>& Chunk = Chunks[ChunkIdx];
				int32 ChunkChannels = 0;
				for (const FNTCVTMaterialSlotCandidate* Slot : Chunk)
				{
					ChunkChannels += Slot->ChannelCount;
				}
				if (ChunkChannels < MinChannels)
				{
					++Result.SkippedLowBenefitChunks;
					continue;
				}

				// 按 (Semantic, TexturePath) 规范排序生成跨材质唯一键。
				TArray<const FNTCVTMaterialSlotCandidate*> CanonicalOrder = Chunk;
				CanonicalOrder.Sort([](const FNTCVTMaterialSlotCandidate& A, const FNTCVTMaterialSlotCandidate& B)
				{
					if (A.Semantic != B.Semantic)
					{
						return static_cast<int32>(A.Semantic) < static_cast<int32>(B.Semantic);
					}
					return A.TexturePath < B.TexturePath;
				});

				const FString Key = BuildCanonicalKey(CanonicalOrder);
				int32 SetIndex = INDEX_NONE;
				if (const int32* ExistingIdx = KeyToSetIndex.Find(Key))
				{
					SetIndex = *ExistingIdx;
				}
				else
				{
					SetIndex = Result.PlannedSets.Num();
					KeyToSetIndex.Add(Key, SetIndex);

					FNTCVTPlannedSet NewSet;
					NewSet.CanonicalKey = Key;
					NewSet.Width = Res.X;
					NewSet.Height = Res.Y;
					NewSet.TotalChannels = ChunkChannels;
					NewSet.SuggestedName = FString::Printf(TEXT("TS_VT_%03d_%s"), SetIndex, *MatShortName);
					NewSet.Slots.Reserve(CanonicalOrder.Num());
					for (const FNTCVTMaterialSlotCandidate* Slot : CanonicalOrder)
					{
						FNTCVTPlannedSetSlot SetSlot;
						SetSlot.Semantic = Slot->Semantic;
						SetSlot.PreferredParameterName = Slot->ParameterName;
						SetSlot.PreferredAssociation = Slot->Association;
						SetSlot.PreferredLayerIndex = Slot->LayerIndex;
						SetSlot.TexturePath = Slot->TexturePath;
						SetSlot.ChannelCount = Slot->ChannelCount;
						NewSet.Slots.Add(MoveTemp(SetSlot));
					}
					Result.PlannedSets.Add(MoveTemp(NewSet));
				}

				// 将材质中的每个参数槽映射到该 PlannedSet 对应的 SlotIndex（按规范序一对一对齐）。
				for (int32 SlotIdx = 0; SlotIdx < CanonicalOrder.Num(); ++SlotIdx)
				{
					const FNTCVTMaterialSlotCandidate* Slot = CanonicalOrder[SlotIdx];
					FNTCVTPlannedMaterialOverride Override;
					Override.MaterialPath = Slot->MaterialPath;
					Override.ParameterName = Slot->ParameterName;
					Override.Association = Slot->Association;
					Override.LayerIndex = Slot->LayerIndex;
					Override.PlannedSetIndex = SetIndex;
					Override.SlotIndex = SlotIdx;
					Result.MaterialOverrides.Add(MoveTemp(Override));

					UniqueTextures.Add(Slot->TexturePath);
					++Result.MatchedSlots;
				}
				EligibleMaterialSet.Add(MatPath);
			}
		}
	}

	Result.EligibleMaterials = EligibleMaterialSet.Num();
	Result.UniqueSourceTextures = UniqueTextures.Num();
	return Result;
}
