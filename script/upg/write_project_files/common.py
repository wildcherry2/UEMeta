import json
import logging
import shutil
from pathlib import Path

from upg._toolchain.windows import get_windows_sdk_version


def write_harness_sources(major: int, minor: int, patch: int, unreal_root: Path, headers: list[str],
                          modules: list[str], additional_project_statements: str) -> tuple[Path, str | None]:
    """Return the project and the marker contents to write after successful generation."""
    project_root = unreal_root.parent / "MetadataHarness"
    uproject = project_root / "MetadataHarness.uproject"
    project_sources = project_root / "Source" / "MetadataHarness"
    target_cs = project_root / "Source" / "MetadataHarness.Target.cs"
    build_cs = project_sources / "MetadataHarness.Build.cs"
    harness_header = project_sources / "MetadataHarness.h"
    harness_cpp = project_sources / "MetadataHarness.cpp"
    analysis_cpp = project_sources / "MetadataAnalysis.cpp"

    marker_contents = f"{major}{minor}{patch}{headers}{modules}"

    if project_root.exists():
        marker = project_root / ".proj"
        if marker.exists() and marker.read_text() == marker_contents:
            logging.info(f"Project file {uproject} is up to date")
            return uproject, None
        shutil.rmtree(project_root)

    project_sources.mkdir(parents=True, exist_ok=True)

    with open(uproject, "w", encoding="utf-8") as uproject_file:
        uproject_file.write(json.dumps(get_uproject(major, minor, patch)))

    with open(target_cs, "w", encoding="utf-8") as target_cs_file:
        target_cs_file.write(get_target_cs(major, minor))

    with open(build_cs, "w", encoding="utf-8") as build_cs_file:
        build_cs_file.write(get_build_cs(major, minor, modules))

    with open(harness_header, "w", encoding="utf-8") as harness_header_file:
        harness_header_file.write(get_metadata_harness_h(major, minor))

    with open(harness_cpp, "w", encoding="utf-8") as harness_cpp_file:
        harness_cpp_file.write("""
            #include "MetadataHarness.h"
            #include "Modules/ModuleManager.h"
            IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, MetadataHarness, "MetadataHarness");
        """)

    with open(analysis_cpp, "w", encoding="utf-8") as analysis_cpp_file:
        analysis_cpp_file.write(get_metadata_analysis_cpp(major, minor, headers, additional_project_statements))
    return uproject, marker_contents


def get_uproject(major: int, minor: int, patch: int):
    out = {
        "FileVersion": 3,
        "EngineAssociation": f"{major}.{minor}.{patch}",
        "Category": "",
        "Description": "",
        "Modules": [
            {
                "Name": "MetadataHarness",
                "Type": "Runtime",
                "LoadingPhase": "Default"
            }
        ]
    }

    if major == 4 and minor <= 4:
        # noinspection bad-index
        out["Plugins"] = [
            {
                "Name": "OculusRift",
                "Enabled": False
            }
        ]

    return out


def get_target_cs(major: int, minor: int):
    version = (major, minor)
    if major == 4 and minor < 16:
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

    rules = []
    if version >= (4, 24):
        rules.append('DefaultBuildSettings = BuildSettingsVersion.Latest;')
    if version >= (5, 1):
        rules.append('IncludeOrderVersion = EngineIncludeOrderVersion.Latest;')

    windows_rules = []
    if (4, 20) <= version <= (5, 3):
        sdk_version = get_windows_sdk_version(major, minor)
        windows_rules.append(f'WindowsPlatform.WindowsSdkVersion = WindowsPlatform.WindowsSdkVersion ?? "{sdk_version}";')
    if (4, 16) <= version <= (5, 0):
        windows_rules.append('GlobalDefinitions.Add("NTDDI_WIN10_GE=0x0A000010");')

    if windows_rules:
        rules.extend(["if (Target.Platform == UnrealTargetPlatform.Win64)", "{"])
        rules.extend(f"    {rule}" for rule in windows_rules)
        rules.append("}")

    statements = "".join(f"\n        {rule}" for rule in rules)
    return f"""using UnrealBuildTool;

                public class MetadataHarnessTarget : TargetRules
                {{
                    public MetadataHarnessTarget(TargetInfo Target) : base(Target)
                    {{
                        Type = TargetType.Game;
                        ExtraModuleNames.Add("MetadataHarness");{statements}
                    }}
                }}
            """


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


def get_metadata_harness_h(major: int, minor: int):
    if major == 4 and minor < 14:
        return """
                    #pragma once
                    #include "CoreUObject.h"
                """
    if major == 4 and minor == 14:
        return """
                    #pragma once
                    #include "Core.h"
                    #include "UObject/ObjectMacros.h"
                """
    return """
                    #pragma once
                    #include "CoreMinimal.h"
                """


def get_metadata_analysis_cpp(major: int, minor: int, include_list: list[str], additional_project_statements: str) -> str:
    includes = "".join(f'#include "{header.replace("\\", "/")}"\n' for header in include_list)
    if major == 4 and minor <= 14:
        includes = includes.replace("CoreMinimal.h", "Core.h")
        if minor < 14:
            includes = includes.replace("UObject/Object.h", "CoreUObject.h")
    return f'#include "MetadataHarness.h"\n{includes}\n{additional_project_statements}'
