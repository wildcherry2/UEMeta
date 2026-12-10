
def get_build_cs(major: int, minor: int, modules: list[str]):
    module_names = ", ".join(f'"{name}"' for name in modules)
    constructor = "MetadataHarness(ReadOnlyTargetRules Target) : base(Target)"
    pch = "UseExplicitOrSharedPCHs"
    rules = []
    if major == 4:
        pch = "NoPCHs" if minor >= 22 else "NoSharedPCHs"
        # Keep the analysis file in its own compiler action within the full build.
        unity_rule = "bUseUnity = false;" if minor >= 24 else "bFasterWithoutUnity = true;"
        if minor >= 16:
            rules.append(unity_rule)
        if minor < 22:
            rules.append("MinFilesUsingPrecompiledHeaderOverride = 999999;")
        if minor < 16:
            constructor = "MetadataHarness(TargetInfo Target)"
            rules.append('Definitions.Add("NTDDI_WIN10_GE=0x0A000010");')
            rules.append(unity_rule)

    statements = "".join(f"\n        {rule}" for rule in rules)
    return f"""using UnrealBuildTool;

public class MetadataHarness : ModuleRules
{{
    public {constructor}
    {{
        PCHUsage = PCHUsageMode.{pch};{statements}

        PublicDependencyModuleNames.AddRange(new string[]
        {{
            {module_names}
        }});
    }}
}}
"""
