// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using UnrealBuildTool;
using System.Collections.Generic;

// 与 NTCEditor.Target.cs 同一原因：占住 Target.cs，避免 UBT 生成名为 NTC 的空游戏模块。
public class NTCTarget : TargetRules
{
	public NTCTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Game;
		DefaultBuildSettings = BuildSettingsVersion.V7;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_8;
		ExtraModuleNames.Add("NTCHost");

		// Test 构建默认关闭 GPU Marker（ALLOW_PROFILEGPU_IN_TEST=0），会同时剔除 RHI 完整 Breadcrumb 与 WinPixEventRuntime；
		// 仅在 Test 下启用 Unique 环境并开启 bAllowProfileGPUInTest，供 RenderDoc 截帧查看完整 RDG/RHI Pass 层级，且不污染共享引擎缓存。
		if (Target.Configuration == UnrealTargetConfiguration.Test)
		{
			BuildEnvironment = TargetBuildEnvironment.Unique;
			bAllowProfileGPUInTest = true;
		}
	}
}
