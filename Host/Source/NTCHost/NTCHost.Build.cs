// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using UnrealBuildTool;

public class NTCHost : ModuleRules
{
	public NTCHost(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"NTC",
			"NTCVTProducer"
		});

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PublicSystemLibraries.Add("dxgi.lib");
		}
	}
}
