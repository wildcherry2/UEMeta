
def get_build_cs(major: int, minor: int, patch: int, modules: list[str]):
    module_names = ", ".join(f'"{name}"' for name in modules)
    ue4_rules = ""
    if major == 4:
        # Keep the analysis file in its own compiler action within the full build.
        ue4_rules = "bUseUnity = false;" if minor >= 24 else "bFasterWithoutUnity = true;"
    if major == 4 and minor <= 15:
        return f"""
                    using UnrealBuildTool;
                    public class MetadataHarness : ModuleRules
                    {{
                        public MetadataHarness(TargetInfo Target)
                        {{
                            PCHUsage = PCHUsageMode.NoSharedPCHs;
                            MinFilesUsingPrecompiledHeaderOverride = 999999;
                            Definitions.Add("NTDDI_WIN10_GE=0x0A000010");
                            {ue4_rules}

                            PublicDependencyModuleNames.AddRange(new string[]
                            {{
                                {module_names}
                            }});
                        }}
                    }}
                """
    else:
        pch = "UseExplicitOrSharedPCHs"
        if major == 4:
            pch = "NoPCHs" if minor >= 22 else "NoSharedPCHs"
            if minor < 22:
                ue4_rules += "\n                    MinFilesUsingPrecompiledHeaderOverride = 999999;"
        return f"""
            using UnrealBuildTool;
            public class MetadataHarness : ModuleRules
            {{
                public MetadataHarness(ReadOnlyTargetRules Target) : base(Target)
                {{
                    PCHUsage = PCHUsageMode.{pch};
                    {ue4_rules}

                    PublicDependencyModuleNames.AddRange(new string[]
                    {{
                        {module_names}
                    }});
                }}
            }}
        """
