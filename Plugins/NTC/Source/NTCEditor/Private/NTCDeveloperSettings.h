#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "NTCDeveloperSettings.generated.h"

/** Cook 开关。默认关，避免没看过日志就把源贴图从包里拿掉。 */
UCLASS(config = Game, defaultconfig, meta = (DisplayName = "NTC"))
class NTCEDITOR_API UNTCDeveloperSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	UPROPERTY(config, EditAnywhere, Category = "Cook")
	bool bStripSourceTexturesWhenCooking = false;

	virtual FName GetCategoryName() const override
	{
		return TEXT("Plugins");
	}
};
