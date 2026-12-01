using UnrealBuildTool;

public class TeamPresence : ModuleRules
{
	public TeamPresence(ReadOnlyTargetRules Target) : base(Target)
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
			"EditorSubsystem",
			"ToolMenus",
			"Settings",
			"HTTP",
			"Json",
			"ContentBrowser",
			"AssetRegistry",
			"LevelEditor"
		});
	}
}
