#pragma once

#include "CoreMinimal.h"
#include "NTCEditorLibrary.h"

FNTCPreflightReport NTCEditor_AnalyzeFolder(const FString& Folder, bool bShowDialog);
bool NTCEditor_BindFolder(const FString& Folder, bool bShowDialog, bool bAutoQueueCompress, bool bIgnorePreflightGate = false);
void NTCEditor_RegisterFolderMenu();
void NTCEditor_UnregisterFolderMenu();
