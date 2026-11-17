#pragma once

#include "CoreMinimal.h"
#include "NTCInferenceMode.generated.h"

/** 三种呈现模式。v1 只执行 None / OnLoad；后两个枚举留着，避免以后改序列化。 */
UENUM(BlueprintType)
enum class ENTCInferenceMode : uint8
{
	None UMETA(DisplayName = "None"),
	OnLoad UMETA(DisplayName = "On Load"),
	OnSample UMETA(DisplayName = "On Sample"),
	Mixed UMETA(DisplayName = "Mixed"),
};

/**
 * GetSupportedModes 的位。和 ENTCInferenceMode 的数值不是一回事：
 * 枚举要稳定序列化，位标志只回答「这台机器现在能跑哪种」。
 */
enum class ENTCSupportedModeFlags : uint8
{
	OnLoad = 1 << 0,
	OnSample = 1 << 1,
};
