// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using UnrealBuildTool;

public class NTCVTProducer : ModuleRules
{
	public NTCVTProducer(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDefinitions.Add("WITH_NTC_VT_PRODUCER=1");

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"RenderCore",
			"RHI",
			"NTC"
		});

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Projects",
			"Renderer"
		});
	}
}
