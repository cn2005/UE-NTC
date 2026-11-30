// Copyright (c) 2026 cn2005. MIT. See LICENSE.

#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "NTCPageDecompressShader.h"
#include "NTCTextureSet.h"
#include "NTCVTPayloadLoader.h"
#include "NTCVTProducerModule.h"
#include "NTCVirtualTextureLayer.h"
#include "PixelFormat.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "TextureResource.h"
#include "VT/CopyCompressShader.h"
#include "VirtualTextureEnum.h"

#if WITH_DEV_AUTOMATION_TESTS

EVTRequestPageStatus NTCVTTest_RequestPageOnWorkerThread(const FVirtualTextureProducerHandle& Handle, uint8 LayerMask, uint8 VLevel, uint64 VAddress);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNTCVTD3D12SmokeTest,
	"NTC.VT.Smoke.D3D12MultiLayerBCnAndLazyLRU",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNTCVTD3D12SmokeTest::RunTest(const FString& Parameters)
{
	if (!GDynamicRHI || GDynamicRHI->GetInterfaceType() != ERHIInterfaceType::D3D12)
	{
		AddInfo(TEXT("Skipping D3D12 GPU smoke test under non-D3D12/NullRHI."));
		return true;
	}

	// 1. 验证 P-A1 引擎补丁在真实 D3D12 设备上生效。
	TestTrue(TEXT("PF_B4G4R4A4 must be supported on D3D12"), GPixelFormats[PF_B4G4R4A4].Supported);

	// 2. 验证 FNTCPageDecompressCS（M1 多层单次 MLP）与 UE 内建 FCopyCompressCS（BC7/BC5/BC4）均已编入 ShaderMap。
	TestTrue(TEXT("D3D12 SM6 feature level required"), GMaxRHIFeatureLevel >= ERHIFeatureLevel::SM6);
	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(ERHIFeatureLevel::SM6);
	TestNotNull(TEXT("SM6 GlobalShaderMap must exist"), ShaderMap);
	if (ShaderMap)
	{
		TShaderMapRef<FNTCPageDecompressCS> DecompressShader(ShaderMap);
		TestTrue(TEXT("FNTCPageDecompressCS must be compiled and valid"), DecompressShader.IsValid());

		FCopyCompressCS::FPermutationDomain BC7Perm;
		BC7Perm.Set<FCopyCompressCS::FSourceTextureSelector>(false);
		BC7Perm.Set<FCopyCompressCS::FDestSrgb>(false);
		BC7Perm.Set<FCopyCompressCS::FCompressionFormatDim>(FCopyCompressCS::GetCompressionPermutation(PF_BC7));
		TShaderMapRef<FCopyCompressCS> CompressShader(ShaderMap, BC7Perm);
		TestTrue(TEXT("Exported UE FCopyCompressCS (BC7) must be valid"), CompressShader.IsValid());
	}

	// 3. 加载真实 2K 5 通道 PBR .ntc 资产，验证按需单 Mip 解压（M2）与 3 槽共享 Producer（M1）。
	UNTCTextureSet* TextureSet = LoadObject<UNTCTextureSet>(nullptr, TEXT("/Game/TestPBR/NTC/TS_TestPBR.TS_TestPBR"));
	TestNotNull(TEXT("TS_TestPBR asset must exist in Host/Content"), TextureSet);
	if (!TextureSet)
	{
		return false;
	}

	{
		TArray<uint8> RawPayload;
		TestTrue(TEXT("CopyCompressedPayload succeeds"), TextureSet->CopyCompressedPayload(RawPayload));
		TArray<FNTCVTLatentSlice> FineMip0Slices;
		FString DecompressError;
		TestTrue(TEXT("On-demand NTCVTDecompressLatentMip(0) succeeds"), NTCVTDecompressLatentMip(RawPayload, 0, FineMip0Slices, DecompressError));
		TestTrue(TEXT("Fine mip 0 produced >= 1 slice"), FineMip0Slices.Num() > 0);
	}

	// 记录测试前基线（同进程前置编辑器测试可能已加载场景中的其它 VTL 资产），以增量与回落验证零泄漏。
	const FNTCVTRuntimeStats BaselineStats = FNTCVTProducerModule::GetRuntimeStats();

	TArray<UNTCVirtualTextureLayer*> Layers;
	TArray<FVirtualTextureProducerHandle> Handles;
	for (int32 Slot = 0; Slot < 3; ++Slot)
	{
		UNTCVirtualTextureLayer* Layer = NewObject<UNTCVirtualTextureLayer>(GetTransientPackage(), NAME_None, RF_Transient);
		Layer->TextureSet = TextureSet;
		Layer->SlotIndex = Slot;
		Layer->TileSize = 128;
		Layer->TileBorderSize = 4;
		Layer->UpdateResource();
		Layers.Add(Layer);
	}
	FlushRenderingCommands();

	for (int32 Slot = 0; Slot < 3; ++Slot)
	{
		FTextureResource* BaseRes = Layers[Slot]->GetResource();
		TestNotNull(*FString::Printf(TEXT("Layer %d resource created"), Slot), BaseRes);
		if (!BaseRes)
		{
			continue;
		}
		FVirtualTexture2DResource* VTRes = BaseRes->GetVirtualTexture2DResource();
		TestNotNull(*FString::Printf(TEXT("Layer %d is FVirtualTexture2DResource"), Slot), VTRes);
		if (!VTRes)
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("Layer %d GetProducerLayerIndex"), Slot), static_cast<int32>(VTRes->GetProducerLayerIndex()), Slot);
		TestTrue(*FString::Printf(TEXT("Layer %d ProducerHandle valid"), Slot), VTRes->GetProducerHandle().IsValid());
		TestTrue(*FString::Printf(TEXT("Layer %d uses BCn physical pool format"), Slot), IsBlockCompressedFormat(VTRes->GetFormat(0)));
		Handles.Add(VTRes->GetProducerHandle());
	}

	TestEqual(TEXT("All 3 layers produced handles"), Handles.Num(), 3);
	if (Handles.Num() == 3)
	{
		TestTrue(TEXT("Slot 0 and Slot 1 share the same ProducerHandle"), Handles[0] == Handles[1]);
		TestTrue(TEXT("Slot 0 and Slot 2 share the same ProducerHandle"), Handles[0] == Handles[2]);

		// 回归验证 P-A2 完整闭环（AllocatedVirtualTexture.cpp + Texture2D.cpp）：
		// 单层 AllocatedVT 绑定共享 Producer 的 Slot 0/1/2 时，PhysicalTexture 必须分别映射到 BC7/BC5/BC4，
		// 而不是全部错读 PhysicalSpace[0]（BC7 BaseColor）。
		EPixelFormat AllocFormats[3] = { PF_Unknown, PF_Unknown, PF_Unknown };
		FRHITexture* AllocTextures[3] = { nullptr, nullptr, nullptr };
		FVirtualTexture2DResource* VTResources[3] = {
			Layers[0]->GetResource()->GetVirtualTexture2DResource(),
			Layers[1]->GetResource()->GetVirtualTexture2DResource(),
			Layers[2]->GetResource()->GetVirtualTexture2DResource()
		};
		ENQUEUE_RENDER_COMMAND(NTCVTTestVerifyAllocatedVTFormats)(
			[VTResources, &AllocFormats, &AllocTextures](FRHICommandListImmediate&)
			{
				for (int32 Idx = 0; Idx < 3; ++Idx)
				{
					if (IAllocatedVirtualTexture* AllocVT = VTResources[Idx]->AcquireAllocatedVT())
					{
						if (FRHITexture* PhysTex = AllocVT->GetPhysicalTexture(0))
						{
							AllocTextures[Idx] = PhysTex;
							AllocFormats[Idx] = PhysTex->GetFormat();
						}
					}
				}
			});
		FlushRenderingCommands();

		TestEqual(TEXT("Slot 0 AllocatedVT PhysicalTexture format is BC7 (BaseColor)"), static_cast<int32>(AllocFormats[0]), static_cast<int32>(PF_BC7));
		TestEqual(TEXT("Slot 1 AllocatedVT PhysicalTexture format is BC5 (Normal)"), static_cast<int32>(AllocFormats[1]), static_cast<int32>(PF_BC5));
		TestEqual(TEXT("Slot 2 AllocatedVT PhysicalTexture format is BC4 (Roughness)"), static_cast<int32>(AllocFormats[2]), static_cast<int32>(PF_BC4));
		TestTrue(TEXT("Slot 0 and Slot 1 bind distinct physical pool textures"), AllocTextures[0] != nullptr && AllocTextures[1] != nullptr && AllocTextures[0] != AllocTextures[1]);
		TestTrue(TEXT("Slot 1 and Slot 2 bind distinct physical pool textures"), AllocTextures[2] != nullptr && AllocTextures[1] != AllocTextures[2]);
	}

	// 验证运行期统计：仅新增 1 个共享 Producer，VRAM/RAM 拆分账本严格增加且满足 实际全链 VRAM >= 逻辑 LRU 驻留。
	const FNTCVTRuntimeStats ActiveStats = FNTCVTProducerModule::GetRuntimeStats();
	TestEqual(TEXT("ActiveProducers == Baseline + 1 for 3 shared slots"), ActiveStats.ActiveProducers, BaselineStats.ActiveProducers + 1);
	TestTrue(TEXT("LatentCacheResidentBytes increased"), ActiveStats.LatentCacheResidentBytes > BaselineStats.LatentCacheResidentBytes);
	TestTrue(TEXT("LatentAllocatedVRAMBytes >= LatentCacheResidentBytes"), ActiveStats.LatentAllocatedVRAMBytes >= ActiveStats.LatentCacheResidentBytes);
	TestTrue(TEXT("WeightsAllocatedVRAMBytes increased"), ActiveStats.WeightsAllocatedVRAMBytes > BaselineStats.WeightsAllocatedVRAMBytes);
	if (FNTCVTProducerModule::UseLazyLatentStreaming())
	{
		TestEqual(TEXT("Lazy mode pins only 2 coarse neural mips initially"), ActiveStats.LatentCacheEntries, BaselineStats.LatentCacheEntries + 2);
		TestTrue(TEXT("Lazy mode increases CompressedPayloadRAMBytes"), ActiveStats.CompressedPayloadRAMBytes > BaselineStats.CompressedPayloadRAMBytes);
	}

	// 3b. 回归测试：在后台工作线程（IsInRenderingThread()==false）调用 RequestPageData，
	// 覆盖 UE 5.8 FVirtualTextureSystem::BeginUpdate 异步 Setup Task 路径：
	// 先触发异步加载（Pending/Available），等待上传就绪后再次在后台线程请求必走 TouchCache + 全局预算并返回 Available。
	if (Handles.Num() == 3)
	{
		FVirtualTexture2DResource* VTRes0 = Layers[0]->GetResource()->GetVirtualTexture2DResource();
		const uint8 CoarsestLevel = static_cast<uint8>(FMath::Max<int32>(static_cast<int32>(VTRes0->GetNumMips()) - 1, 0));
		const EVTRequestPageStatus FirstCoarseStatus = NTCVTTest_RequestPageOnWorkerThread(Handles[0], 0x07u, CoarsestLevel, 0ull);
		TestTrue(TEXT("First worker-thread RequestPageData on coarsest VT level returns Pending or Available"),
			FirstCoarseStatus == EVTRequestPageStatus::Pending || FirstCoarseStatus == EVTRequestPageStatus::Available);

		const EVTRequestPageStatus FineStatus = NTCVTTest_RequestPageOnWorkerThread(Handles[0], 0x07u, 0u, 0ull);
		TestTrue(TEXT("Worker-thread RequestPageData on fine mip returns Pending or Available without crashing"),
			FineStatus == EVTRequestPageStatus::Pending || FineStatus == EVTRequestPageStatus::Available);

		// 等待后台线程池 GDeflate 解压与渲染线程 RHI 上传完成。
		FPlatformProcess::Sleep(0.35f);
		FlushRenderingCommands();

		const EVTRequestPageStatus SecondCoarseStatus = NTCVTTest_RequestPageOnWorkerThread(Handles[0], 0x07u, CoarsestLevel, 0ull);
		TestEqual(TEXT("Resident worker-thread RequestPageData hits TouchCache/GlobalBudget and returns Available"),
			static_cast<int32>(SecondCoarseStatus), static_cast<int32>(EVTRequestPageStatus::Available));
	}

	// 3c. 回归测试：编辑器 PostEditChangeProperty 同步 VirtualTextureStreaming/SRGB/CompressionSettings 与 SlotIndex 钳位。
#if WITH_EDITOR
	{
		UNTCVirtualTextureLayer* EditLayer = NewObject<UNTCVirtualTextureLayer>(GetTransientPackage(), NAME_None, RF_Transient);
		EditLayer->TextureSet = TextureSet;
		EditLayer->SlotIndex = 999;
		EditLayer->VirtualTextureStreaming = false;
		FPropertyChangedEvent DummyEvent(nullptr);
		EditLayer->PostEditChangeProperty(DummyEvent);
		FlushRenderingCommands();
		TestTrue(TEXT("PostEditChangeProperty enforces VirtualTextureStreaming=true"), EditLayer->VirtualTextureStreaming);
		TestTrue(TEXT("PostEditChangeProperty clamps out-of-range SlotIndex"), EditLayer->SlotIndex >= 0 && EditLayer->SlotIndex < TextureSet->Channels.Num());
		EditLayer->ReleaseResource();
		FlushRenderingCommands();
	}
#endif

	// 4. 逐个释放：释放前 2 个后最后一个仍有效，全部释放后 ActiveProducers 与 LatentCache 归零（零泄漏）。
	Layers[0]->ReleaseResource();
	Layers[1]->ReleaseResource();
	FlushRenderingCommands();
	FTextureResource* RemainingBase = Layers[2]->GetResource();
	FVirtualTexture2DResource* RemainingVT = RemainingBase ? RemainingBase->GetVirtualTexture2DResource() : nullptr;
	TestNotNull(TEXT("Last remaining layer VT resource still exists"), RemainingVT);
	if (RemainingVT)
	{
		TestTrue(TEXT("Last remaining layer handle still valid"), RemainingVT->GetProducerHandle().IsValid());
	}

	Layers[2]->ReleaseResource();
	FlushRenderingCommands();

	const FNTCVTRuntimeStats AfterReleaseStats = FNTCVTProducerModule::GetRuntimeStats();
	TestEqual(TEXT("ActiveProducers returns to baseline after all layers released"), AfterReleaseStats.ActiveProducers, BaselineStats.ActiveProducers);
	TestEqual(TEXT("LatentCacheResidentBytes returns to baseline after release"), AfterReleaseStats.LatentCacheResidentBytes, BaselineStats.LatentCacheResidentBytes);
	TestEqual(TEXT("LatentCacheEntries returns to baseline after release"), AfterReleaseStats.LatentCacheEntries, BaselineStats.LatentCacheEntries);
	TestEqual(TEXT("LatentAllocatedVRAMBytes returns to baseline after release"), AfterReleaseStats.LatentAllocatedVRAMBytes, BaselineStats.LatentAllocatedVRAMBytes);
	TestEqual(TEXT("WeightsAllocatedVRAMBytes returns to baseline after release"), AfterReleaseStats.WeightsAllocatedVRAMBytes, BaselineStats.WeightsAllocatedVRAMBytes);
	TestEqual(TEXT("CompressedPayloadRAMBytes returns to baseline after release"), AfterReleaseStats.CompressedPayloadRAMBytes, BaselineStats.CompressedPayloadRAMBytes);
	FNTCVTProducerModule::ResetRuntimeStats();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
