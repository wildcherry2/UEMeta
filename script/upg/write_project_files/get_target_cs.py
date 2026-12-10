def get_windows_sdk_version(major: int, minor: int) -> str:
    # SDK 19041's enum operators avoid C4577 with UE 4.20–4.21's DirectX headers.
    return "10.0.19041.0" if major == 4 and 20 <= minor <= 21 else "10.0.22621.0"


def get_target_cs(major: int, minor: int, patch: int):
    version = (major, minor)
    windows_rules = []
    if (4, 20) <= version <= (5, 3):
        sdk_version = get_windows_sdk_version(major, minor)
        windows_rules.append(f'WindowsPlatform.WindowsSdkVersion = WindowsPlatform.WindowsSdkVersion ?? "{sdk_version}";')
    if (4, 16) <= version <= (5, 0):
        windows_rules.append('GlobalDefinitions.Add("NTDDI_WIN10_GE=0x0A000010");')

    windows_settings = ""
    if windows_rules:
        statements = "\n".join(f"{rule}" for rule in windows_rules)
        windows_settings = f"""
                            if (Target.Platform == UnrealTargetPlatform.Win64)
                            {{
                                {statements}
                            }}"""

    if version >= (5, 1):
        return f"""
                    using UnrealBuildTool;

                    public class MetadataHarnessTarget : TargetRules
                    {{
                        public MetadataHarnessTarget(TargetInfo Target) : base(Target)
                        {{
                            Type = TargetType.Game;
                            ExtraModuleNames.Add("MetadataHarness");
                            DefaultBuildSettings = BuildSettingsVersion.Latest;
                            IncludeOrderVersion = EngineIncludeOrderVersion.Latest;{windows_settings}
                        }}
                    }}
                """
    elif major == 5 or (major == 4 and minor >= 24):
        return f"""
                    using UnrealBuildTool;

                    public class MetadataHarnessTarget : TargetRules
                    {{
                        public MetadataHarnessTarget(TargetInfo Target) : base(Target)
                        {{
                            Type = TargetType.Game;
                            ExtraModuleNames.Add("MetadataHarness");
                            DefaultBuildSettings = BuildSettingsVersion.Latest;{windows_settings}
                        }}
                    }}
                """

    elif major == 4 and 16 <= minor <= 23:
        return f"""
                    using UnrealBuildTool;
    
                    public class MetadataHarnessTarget : TargetRules
                    {{
                        public MetadataHarnessTarget(TargetInfo Target) : base(Target)
                        {{
                            Type = TargetType.Game;
                            ExtraModuleNames.Add("MetadataHarness");{windows_settings}
                        }}
                    }}
                """

    elif major == 4 and minor < 16:
        return """
                    using UnrealBuildTool;
                    using System.Collections.Generic;

                    public class MetadataHarnessTarget : TargetRules
                    {
                        public MetadataHarnessTarget(TargetInfo Target)
                        {
                            Type = TargetType.Game;
                        }

                        public override void SetupBinaries(
                            TargetInfo Target,
                            ref List<UEBuildBinaryConfiguration> OutBuildBinaryConfigurations,
                            ref List<string> OutExtraModuleNames
                            )
                        {
                            OutExtraModuleNames.Add("MetadataHarness");
                        }
                    }
                """

    raise Exception(f"Unknown Target.cs for version {major}.{minor}.{patch}!")
