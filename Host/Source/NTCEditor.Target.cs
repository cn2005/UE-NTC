// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using UnrealBuildTool;
using System.Collections.Generic;

// 宿主没有游戏模块。产品是 Plugins/NTC 里的模块。
// 若这里 ExtraModuleNames 加一个叫 NTC 的游戏模块，会和插件模块 NTC 在 UBT 里撞名。
// 没有这份 Target.cs 时，UBT 会在 Intermediate/Source 生成同名空模块，同样撞名。
public class NTCEditorTarget : TargetRules
{
	public NTCEditorTarget(TargetInfo Target) : base(Target)
	{
		Type = TargetType.Editor;
		DefaultBuildSettings = BuildSettingsVersion.V7;
		IncludeOrderVersion = EngineIncludeOrderVersion.Unreal5_8;
		ExtraModuleNames.Add("NTCHost");
	}
}
