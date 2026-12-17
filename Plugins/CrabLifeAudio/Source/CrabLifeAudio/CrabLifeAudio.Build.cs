using UnrealBuildTool;

public class CrabLifeAudio : ModuleRules
{
    public CrabLifeAudio(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
        PrivateDependencyModuleNames.AddRange(new[] { "Core", "CoreUObject", "Engine", "InputCore", "FMODStudio" });
    }
}

