#include "NTCSubsystem.h"

#include "NTCCompress.h"
#include "NTCInferenceMode.h"

bool UNTCSubsystem::IsAvailable() const
{
	FString Error;
	return NTCPrepareRuntime(Error);
}

int32 UNTCSubsystem::GetSupportedModes() const
{
	FString Error;
	if (!NTCPrepareRuntime(Error))
	{
		return 0;
	}
	return static_cast<int32>(ENTCSupportedModeFlags::OnLoad);
}
