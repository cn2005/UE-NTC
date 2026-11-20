// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using UnrealBuildTool;

public class NTCEditor : ModuleRules
{
	public NTCEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"ImageCore",
			"AssetRegistry",
			"DeveloperSettings",
			"UnrealEd",
			"SlateCore",
			"ToolMenus",
			"ContentBrowser",
			"AssetTools",
			"NTC"
		});
	}
}
