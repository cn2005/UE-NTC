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
			"RenderCore",
			"ImageCore",
			"AssetRegistry",
			"DeveloperSettings",
			"UnrealEd",
			"SlateCore",
			"ToolMenus",
			"ContentBrowser",
			"AssetTools",
			"AssetDefinition",
			"NTC",
			"NTCVTProducer"
		});
	}
}
