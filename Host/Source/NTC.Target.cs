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
	}
}
