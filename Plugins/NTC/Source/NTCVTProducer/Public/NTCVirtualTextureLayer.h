// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#pragma once

#include "CoreMinimal.h"
#include "Engine/Texture.h"
#include "NTCVirtualTextureLayer.generated.h"

class UNTCTextureSet;
class UTexture2D;

/**
 * 方案 A 槽位代理贴图（UTexture 子类，MCT_TextureVirtual）：
 * 可直接填入现有材质/材质实例的 Virtual Texture 采样参数槽，无需修改任何材质图。
 * 底层由 FNTCVirtualTextureProducer 在缺页时按页执行 GPU MLP 推理并写入 UE 原生 VT 物理池。
 */
UCLASS(BlueprintType, MinimalAPI)
class UNTCVirtualTextureLayer : public UTexture
{
	GENERATED_BODY()

public:
	UNTCVirtualTextureLayer(const FObjectInitializer& ObjectInitializer);

	/** 共享的 L0 NTC 贴图集资产（含 .ntc BulkData 与通道语义表）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture")
	TObjectPtr<UNTCTextureSet> TextureSet = nullptr;

	/** 该代理贴图对应的槽位索引（例如 0=BaseColor, 1=Normal, 2=ORM）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture", meta = (ClampMin = "0", ClampMax = "11"))
	int32 SlotIndex = 0;

	/** 是否自动跟随项目 VT 瓦片规格（r.VT.TileSize / r.VT.TileBorderSize），确保与同材质栈原生 SVT 同规格不触发 AllocateVTStack 断言。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture")
	bool bUseProjectVTTileSettings = true;

	/** 自定义虚拟页有效像素尺寸（仅在 bUseProjectVTTileSettings=false 时生效，典型 128）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture", meta = (ClampMin = "64", ClampMax = "512", EditCondition = "!bUseProjectVTTileSettings"))
	int32 TileSize = 128;

	/** 自定义虚拟页四周边界像素数（仅在 bUseProjectVTTileSettings=false 时生效，典型 4）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture", meta = (ClampMin = "0", ClampMax = "16", EditCondition = "!bUseProjectVTTileSettings"))
	int32 TileBorderSize = 4;

	/** 越界 Border 像素是否按周期 Wrap（无缝贴图推荐 true，非无缝贴图设 false 走 Clamp）。 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture")
	bool bWrapBorder = true;

	/**
	 * PA5 降级回退用源 SVT（可选）：
	 * 仅当保留了源 SVT 时，在能力不足或关闭 r.NTC.VT.Enable 时允许回退；严禁静默回退 v1 On-Load。
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "NTC|VirtualTexture")
	TObjectPtr<UTexture2D> FallbackSourceVT = nullptr;

	//~ Begin UTexture Interface.
	virtual FTextureResource* CreateResource() override;
	virtual ETextureClass GetTextureClass() const override;
	virtual EMaterialValueType GetMaterialType() const override;
	virtual bool IsCurrentlyVirtualTextured() const override { return true; }
	virtual float GetSurfaceWidth() const override;
	virtual float GetSurfaceHeight() const override;
	virtual float GetSurfaceDepth() const override { return 0; }
	virtual uint32 GetSurfaceArraySize() const override { return 0; }
	//~ End UTexture Interface.

	//~ Begin UObject Interface.
	virtual void PostLoad() override;
	//~ End UObject Interface.

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

private:
	/** 从关联 UNTCTextureSet 的通道语义同步 VirtualTextureStreaming/SRGB/CompressionSettings，确保拖拽进材质图时采样器类型自动匹配。 */
	void SyncMetadataFromTextureSet();

	/** 缓存最近一次解析得到的尺寸，供 GetSurfaceWidth/Height 在无 Source 时返回准确值。 */
	UPROPERTY(Transient)
	int32 CachedWidth = 0;

	UPROPERTY(Transient)
	int32 CachedHeight = 0;
};
