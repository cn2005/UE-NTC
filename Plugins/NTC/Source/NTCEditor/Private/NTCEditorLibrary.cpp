#include "NTCEditorLibrary.h"

#include "NTCBindFolder.h"
#include "NTCCompressJob.h"

bool UNTCEditorLibrary::CompressTextureSetSync(UNTCTextureSet* TextureSet, FString& OutError)
{
	return NTCEditor_CompressSync(TextureSet, OutError);
}

void UNTCEditorLibrary::BindFolder(const FString& FolderPath, const bool bShowDialog, const bool bAutoQueueCompress)
{
	NTCEditor_BindFolder(FolderPath, bShowDialog, bAutoQueueCompress);
}
