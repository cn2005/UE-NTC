// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "AssetDefinitionDefault.h"
#include "NTCVirtualTextureLayer.h"
#include "AssetDefinition_NTCVirtualTextureLayer.generated.h"

/**
 * 为 UNTCVirtualTextureLayer 提供独立 AssetDefinition：
 * UE 5.8 内建 TextureEditor 仅对 UTexture2D 开启 VT 预览分支，直接打开非 UTexture2D 的 VT 子类
 * 会把空 TextureRHI 传给 FSimpleElementTexture2DPreviewPS 导致崩溃。
 * 继承 UAssetDefinitionDefault 后，双击 VTL_* 将打开标准属性编辑器（Details 面板）。
 */
UCLASS()
class UAssetDefinition_NTCVirtualTextureLayer : public UAssetDefinitionDefault
{
	GENERATED_BODY()

public:
	virtual FText GetAssetDisplayName() const override
	{
		return NSLOCTEXT("NTC", "AssetDefinition_NTCVirtualTextureLayer", "NTC Virtual Texture Layer");
	}

	virtual TSoftClassPtr<UObject> GetAssetClass() const override
	{
		return UNTCVirtualTextureLayer::StaticClass();
	}

	virtual FLinearColor GetAssetColor() const override
	{
		return FColor(42, 168, 128);
	}

	virtual TConstArrayView<FAssetCategoryPath> GetAssetCategories() const override
	{
		static const auto Categories =
		{
			FAssetCategoryPath(EAssetCategoryPaths::Texture, NSLOCTEXT("NTC", "NTCVTSubMenu", "NTC Virtual Texture"), ECategoryMenuType::Section)
		};
		return Categories;
	}
};
