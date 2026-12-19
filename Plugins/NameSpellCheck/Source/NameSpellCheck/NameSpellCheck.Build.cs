using UnrealBuildTool;

public class NameSpellCheck : ModuleRules
{
	public NameSpellCheck(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"InputCore",
			"Slate",
			"SlateCore",
			"UnrealEd",
			"ToolMenus",
			"AssetRegistry",
			"AssetTools",
			"BlueprintGraph",
			"Kismet"
		});

		// Windows built-in spell checker (ISpellChecker, spellcheck.h)
		PublicSystemLibraries.Add("Ole32.lib");
	}
}
