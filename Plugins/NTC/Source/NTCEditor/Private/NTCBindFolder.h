#pragma once

#include "CoreMinimal.h"

class FNTCEditorModule;

void NTCEditor_BindFolder(const FString& Folder, bool bShowDialog, bool bAutoQueueCompress);
void NTCEditor_RegisterFolderMenu();
void NTCEditor_UnregisterFolderMenu();
