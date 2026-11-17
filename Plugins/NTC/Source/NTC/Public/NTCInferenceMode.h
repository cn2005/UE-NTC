#pragma once

#include "CoreMinimal.h"
#include "NTCInferenceMode.generated.h"

/** 三种呈现模式。v1 只执行 None / OnLoad；后两个枚举留着，避免以后改序列化。 */
UENUM(BlueprintType)
enum class ENTCInferenceMode : uint8
{
	None UMETA(DisplayName = "None"),
	OnLoad UMETA(DisplayName = "On Load"),
	/** v1 不执行。藏起来，避免细节面板里选了又被拒绝。数值留着，以后不用改序列化。 */
	OnSample UMETA(Hidden, DisplayName = "On Sample"),
	Mixed UMETA(Hidden, DisplayName = "Mixed"),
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
