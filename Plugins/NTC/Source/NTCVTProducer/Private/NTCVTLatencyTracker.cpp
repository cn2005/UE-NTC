// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "NTCVTLatencyTracker.h"

namespace
{
double PickNearestRankPercentile(const TArray<double>& SortedSamples, double Percentile)
{
	const int32 Count = SortedSamples.Num();
	if (Count <= 0)
	{
		return 0.0;
	}
	const int32 RankIndex = FMath::Clamp(FMath::CeilToInt(Percentile * static_cast<double>(Count)) - 1, 0, Count - 1);
	return SortedSamples[RankIndex];
}
} // namespace

FNTCVTLatencyTracker::FNTCVTLatencyTracker(int32 InWindowCapacity, int32 InMaxPendingEntries)
	: WindowCapacity(FMath::Max(1, InWindowCapacity))
	, MaxPendingEntries(FMath::Max(1, InMaxPendingEntries))
{
	Samples.Reserve(WindowCapacity);
}

void FNTCVTLatencyTracker::RecordPageMiss(const FNTCVTPageKey& Key, double NowSeconds)
{
	if (PendingStartSeconds.Contains(Key))
	{
		return;
	}

	if (PendingStartSeconds.Num() >= MaxPendingEntries)
	{
		FNTCVTPageKey OldestKey;
		double OldestTime = TNumericLimits<double>::Max();
		bool bFoundOldest = false;
		for (const TPair<FNTCVTPageKey, double>& Pair : PendingStartSeconds)
		{
			if (!bFoundOldest || Pair.Value < OldestTime)
			{
				OldestKey = Pair.Key;
				OldestTime = Pair.Value;
				bFoundOldest = true;
			}
		}
		if (bFoundOldest)
		{
			PendingStartSeconds.Remove(OldestKey);
		}
	}

	PendingStartSeconds.Add(Key, NowSeconds);
}

bool FNTCVTLatencyTracker::RecordPageReady(const FNTCVTPageKey& Key, double NowSeconds)
{
	double StartSeconds = 0.0;
	if (!PendingStartSeconds.RemoveAndCopyValue(Key, StartSeconds))
	{
		return false;
	}

	const double LatencyMs = FMath::Max(0.0, (NowSeconds - StartSeconds) * 1000.0);
	if (Samples.Num() < WindowCapacity)
	{
		Samples.Add(LatencyMs);
	}
	else
	{
		Samples[WriteCursor] = LatencyMs;
		WriteCursor = (WriteCursor + 1) % WindowCapacity;
	}
	return true;
}

FNTCVTLatencySummary FNTCVTLatencyTracker::ComputeSummary() const
{
	FNTCVTLatencySummary Summary;
	Summary.SampleCount = Samples.Num();
	if (Samples.IsEmpty())
	{
		return Summary;
	}

	TArray<double> Sorted = Samples;
	Sorted.Sort();

	Summary.P50Ms = PickNearestRankPercentile(Sorted, 0.50);
	Summary.P95Ms = PickNearestRankPercentile(Sorted, 0.95);
	Summary.P99Ms = PickNearestRankPercentile(Sorted, 0.99);
	Summary.MaxMs = Sorted.Last();
	return Summary;
}

void FNTCVTLatencyTracker::Reset()
{
	PendingStartSeconds.Reset();
	Samples.Reset();
	WriteCursor = 0;
}
