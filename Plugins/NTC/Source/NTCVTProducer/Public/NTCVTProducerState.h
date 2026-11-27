// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "VirtualTexturing.h"

/**
 * PA5 能力探测与降级决策结果（见 docs/On-Sample/NTC-UE-PlanA-Realtime-Spec.md §4.3 & §6 PA5）。
 * 严禁静默回退 v1 On-Load。
 */
enum class ENTCVTFallbackDecision : uint8
{
	UseNTCVT = 0,
	FallbackToSourceSVT,
	RejectWithError
};

/**
 * 运行期环境与资产能力快照，用于独立测试和初始化门控。
 */
struct NTCVTPRODUCER_API FNTCVTCapabilitySnapshot
{
	bool bVTProducerEnabled = true;
	bool bIsD3D12 = false;
	bool bSupportsSM64 = false;
	bool bSupportsB4G4R4A4 = false;
	bool bLibNTCLoaded = false;
	bool bHasValidNtcPayload = false;
	/** 仅当资产仍保留源贴图（未 Cook 剥离）且为 SVT 时为 true。 */
	bool bHasSourceSVTFallback = false;
};

struct NTCVTPRODUCER_API FNTCVTCapabilityResult
{
	ENTCVTFallbackDecision Decision = ENTCVTFallbackDecision::RejectWithError;
	FString Reason;
};

/**
 * 方案 A Seam 2：评估当前环境与资产是否允许启用 NTC VT Producer。
 */
struct NTCVTPRODUCER_API FNTCVTCapabilityPolicy
{
	static FNTCVTCapabilityResult Evaluate(const FNTCVTCapabilitySnapshot& Snapshot);
};

/**
 * 方案 A Seam 2：Producer 缺页请求状态机与每帧预算节流器。
 * 封装 RequestPageData 的确定性状态转移：Available / Pending / Saturated / Invalid。
 */
class NTCVTPRODUCER_API FNTCVTPageRequestGate
{
public:
	void Initialize(uint8 InMaxLevel, int32 InMaxPagesPerFrame);
	void BeginFrame(int32 InMaxPagesPerFrame);

	/**
	 * 评估一次缺页请求应返回给 UE VT 的状态。
	 * 若所需 NeuralMip 未驻留且尚未在途，outShouldScheduleLoad 置为 true。
	 */
	EVTRequestPageStatus EvaluateRequest(uint8 VLevel, int32 RequiredNeuralMip, bool& OutShouldScheduleLoad);

	void MarkNeuralMipResident(int32 NeuralMip);
	void EvictNeuralMip(int32 NeuralMip);
	void MarkDeviceLost();
	void Reset();

	int32 GetDispatchedThisFrame() const { return PagesDispatchedThisFrame; }
	bool IsNeuralMipResident(int32 NeuralMip) const { return ResidentNeuralMips.Contains(NeuralMip); }
	bool IsNeuralMipPending(int32 NeuralMip) const { return PendingNeuralMips.Contains(NeuralMip); }

private:
	bool bInitialized = false;
	bool bDeviceLost = false;
	uint8 MaxLevel = 0;
	int32 MaxPagesPerFrame = 8;
	int32 PagesDispatchedThisFrame = 0;
	TSet<int32> ResidentNeuralMips;
	TSet<int32> PendingNeuralMips;
};
