#include "NTCLog.h"

#include "Core/NtcDecode.h"
#include "HAL/PlatformProcess.h"
#include "Modules/ModuleManager.h"
#include "Misc/Paths.h"

DEFINE_LOG_CATEGORY(LogNTC);

namespace
{
void* GLibNTC = nullptr;
}

class FNTCModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
#if NTC_WITH_LIBNTC
		const FString Directory = FPaths::GetPath(FModuleManager::Get().GetModuleFilename(TEXT("NTC")));
		const FString DllPath = Directory / TEXT("libntc.dll");
		GLibNTC = FPlatformProcess::GetDllHandle(*DllPath);
		ntc_set_library_loaded(GLibNTC != nullptr);
		if (GLibNTC)
		{
			UE_LOG(LogNTC, Display, TEXT("Mode=None Asset=None API=DX12 Phase=Startup libntc loaded"));
		}
		else
		{
			UE_LOG(LogNTC, Error, TEXT("Mode=None Asset=None API=DX12 Phase=LoadLibrary missing %s"), *DllPath);
		}
#else
		ntc_set_library_loaded(false);
		UE_LOG(LogNTC, Display, TEXT("Mode=None Asset=None API=DX12 Phase=Startup LibNTC SDK is not configured"));
#endif
	}

	virtual void ShutdownModule() override
	{
		ntc_runtime_shutdown();
		if (GLibNTC)
		{
			FPlatformProcess::FreeDllHandle(GLibNTC);
			GLibNTC = nullptr;
		}
		ntc_set_library_loaded(false);
	}
};

IMPLEMENT_MODULE(FNTCModule, NTC)
