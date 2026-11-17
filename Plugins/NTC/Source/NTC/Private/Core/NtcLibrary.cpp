#include "Core/NtcDecode.h"
#include "NTCCompress.h"

#if NTC_WITH_LIBNTC
#pragma push_macro("NTC_API")
#undef NTC_API
#include <libntc/ntc.h>
#pragma pop_macro("NTC_API")
#endif

namespace
{
bool GLibraryLoaded = false;
}

void ntc_set_library_loaded(const bool bLoaded)
{
	GLibraryLoaded = bLoaded;
}

bool ntc_is_library_loaded()
{
	return GLibraryLoaded;
}

std::string ntc_library_version()
{
#if NTC_WITH_LIBNTC
	if (!GLibraryLoaded)
	{
		return "missing";
	}
	const ntc::VersionInfo Info = ntc::GetLibraryVersion();
	return std::to_string(Info.major) + "." + std::to_string(Info.minor) + "." + std::to_string(Info.point);
#else
	return "missing";
#endif
}

NTC_API FString NTCGetLibraryVersion()
{
	return UTF8_TO_TCHAR(ntc_library_version().c_str());
}

NTC_API bool NTCPrepareRuntime(FString& OutError)
{
	std::string Error;
	if (!ntc_prepare_runtime(Error))
	{
		OutError = UTF8_TO_TCHAR(Error.c_str());
		return false;
	}
	OutError.Reset();
	return true;
}
