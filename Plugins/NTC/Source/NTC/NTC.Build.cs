// Copyright (c) 2026 cn2005. MIT. See LICENSE.

using System.IO;
using UnrealBuildTool;

public class NTC : ModuleRules
{
	public NTC(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine"
		});

		// 缺 SDK 时插件仍能加载。解码和训练的实现留在 #if 后面，调用处返回错误。
		string ThirdParty = Path.GetFullPath(Path.Combine(ModuleDirectory, "../../ThirdParty/LibNTC"));
		string IncludeDir = Path.Combine(ThirdParty, "include");
		string Lib = Path.Combine(ThirdParty, "lib", "Win64", "libntc.lib");
		string Dll = Path.Combine(ThirdParty, "bin", "Win64", "libntc.dll");
		bool bHasSdk = Target.Platform == UnrealTargetPlatform.Win64
			&& Directory.Exists(Path.Combine(IncludeDir, "libntc"))
			&& File.Exists(Lib)
			&& File.Exists(Dll);

		PublicDefinitions.Add(bHasSdk ? "NTC_WITH_LIBNTC=1" : "NTC_WITH_LIBNTC=0");
		if (!bHasSdk)
		{
			return;
		}

		PublicIncludePaths.Add(IncludeDir);
		PublicDefinitions.Add("NTC_STATIC=0");
		PublicAdditionalLibraries.Add(Lib);
		PublicDelayLoadDLLs.Add("libntc.dll");
		PublicSystemLibraries.AddRange(new string[]
		{
			"delayimp.lib",
			"d3d12.lib",
			"dxgi.lib"
		});

		// LoadLibrary 从模块目录找 DLL，所以要拷到编辑器/游戏的 Binaries 旁边，而不是引擎 exe 目录。
		RuntimeDependencies.Add(Path.Combine("$(BinaryOutputDir)", "libntc.dll"), Dll);
		// 训练只在编辑器里跑。游戏目标不把 CUDA 运行库打进包。
		string CudaRuntime = Path.Combine(ThirdParty, "bin", "Win64", "cudart64_12.dll");
		if (Target.bBuildEditor && File.Exists(CudaRuntime))
		{
			RuntimeDependencies.Add(Path.Combine("$(BinaryOutputDir)", "cudart64_12.dll"), CudaRuntime);
		}
	}
}
