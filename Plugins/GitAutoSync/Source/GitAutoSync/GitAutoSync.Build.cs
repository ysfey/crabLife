using UnrealBuildTool;

public class GitAutoSync : ModuleRules
{
	public GitAutoSync(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
			"Slate",
			"SlateCore",
			"UnrealEd",
			"MainFrame",
			"Projects",
			"ToolMenus",
			"ContentBrowser",
			"AssetRegistry"
		});
	}
}
