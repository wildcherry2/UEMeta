import json
import logging
import shutil
import sys
from pathlib import Path
from xml.etree import ElementTree

from upg.build.get_legacy_linux_toolchain import patch_legacy_linux_clang_compatibility
from upg.build.get_ubt_env import get_ubt_env
from upg.build.get_vcvars_command import get_vcvars_command
from upg.write_project_files.get_build_cs import get_build_cs
from upg.write_project_files.get_metadata_harness_h import get_metadata_harness_h
from upg.write_project_files.get_target_cs import get_target_cs, get_windows_sdk_version
from upg.write_project_files.get_uproject import get_uproject
from upg.write_project_files.get_metadata_analysis import get_metadata_analysis
from upg.write_project_files.patch_ue4_windows import patch_ue4_windows
from utility import execute

def write_project_files(major: int, minor: int, patch: int, unreal_root: Path, headers: list[str],
                        modules: list[str], inject_vars_script: Path) -> Path:
    project_root = unreal_root.parent / "MetadataHarness"
    uproject = project_root / "MetadataHarness.uproject"
    project_sources = project_root / "Source" / "MetadataHarness"
    target_cs = project_root / "Source" / "MetadataHarness.Target.cs"
    build_cs = project_sources / "MetadataHarness.Build.cs"
    harness_header = project_sources / "MetadataHarness.h"
    harness_cpp = project_sources / "MetadataHarness.cpp"
    analysis_cpp = project_sources / "MetadataAnalysis.cpp"

    proj_str = f"{major}{minor}{patch}{headers}{modules}"

    if sys.platform == "win32":
        if major == 4:
            patch_ue4_windows(unreal_root, minor)
        if (4, 20) <= (major, minor) <= (5, 3):
            # UnrealHeaderTool can build as a separate target.
            write_windows_build_config(unreal_root, major, minor)

    if project_root.exists():
        if(project_root / ".proj").exists():
            with open(project_root / ".proj", "r") as proj_made_file:
                if proj_made_file.read() == proj_str:
                    logging.info(f"Project file {uproject} is up to date")
                    return uproject
        shutil.rmtree(project_root)

    project_sources.mkdir(parents=True, exist_ok=True)

    with open(uproject, "w", encoding="utf-8") as uproject_file:
        uproject_file.write(json.dumps(get_uproject(major, minor, patch)))

    with open(target_cs, "w", encoding="utf-8") as target_cs_file:
        target_cs_file.write(get_target_cs(major, minor, patch))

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
        analysis_cpp_file.write(get_metadata_analysis(major, minor, headers))

    generate_project_files_script = unreal_root / f"GenerateProjectFiles.{"bat" if sys.platform == "win32" else "sh"}"

    args = [str(generate_project_files_script), f"-project={uproject}", "-game"]
    if sys.platform == "linux" and (major, minor) <= (5, 1):
        # Older Linux UBT can dereference a missing compiler path in its VS Code generator.
        args.append("-Makefile")
    if major == 4 and sys.platform == "win32":
        execute(get_vcvars_command(inject_vars_script, [*args, "-engine"]), cwd=unreal_root,
                shell=True, addl_env=get_ubt_env(major, minor))
    elif sys.platform == "linux" and (major == 5 or (major == 4 and minor <= 19)):
        if (major, minor) <= (4, 5):
            patch_legacy_linux_project_generator(unreal_root)
        if (major, minor) <= (4, 4):
            patch_legacy_linux_clang_compatibility(unreal_root, minor=minor)
        execute([*args, "engine"], addl_env=get_ubt_env(major, minor, unreal_root=unreal_root))
    else:
        execute([*args, "engine"], addl_env=get_ubt_env() if major == 5 else None)

    with open(project_root / ".proj", "w", encoding="utf-8") as project_made_file:
        project_made_file.write(proj_str)

    return uproject


def patch_legacy_linux_project_generator(unreal_root: Path) -> None:
    script = unreal_root / "Engine/Build/BatchFiles/Linux/GenerateProjectFiles.sh"
    if not script.is_file():
        return
    contents = script.read_text(encoding="utf-8")
    # Xenial moved the .NET Framework 4.0 reference assemblies to a separate package.
    patched = contents.replace("libmono-corlib4.0-cil", "mono-reference-assemblies-4.0", 1)
    # Setup already extracted the release archives using the host's authenticated downloader.
    patched = patched.replace('\nif [ "$IS_GITHUB_BUILD" = true ]; then\n',
                              '\nif [ -f ../.setup ]; then\n'
                              '  echo "Using extracted release dependencies"\n'
                              'elif [ "$IS_GITHUB_BUILD" = true ]; then\n', 1)
    if patched != contents:
        script.write_text(patched, encoding="utf-8")


def write_windows_build_config(unreal_root: Path, major: int, minor: int) -> None:
    config_path = unreal_root / "Engine/Saved/UnrealBuildTool/BuildConfiguration.xml"
    namespace = "https://www.unrealengine.com/BuildConfiguration"
    tag = f"{{{namespace}}}"
    if config_path.exists():
        parser = ElementTree.XMLParser(target=ElementTree.TreeBuilder(insert_comments=True))
        config = ElementTree.parse(config_path, parser).getroot()
    else:
        config = ElementTree.Element(f"{tag}Configuration")

    windows = config.find(f"{tag}WindowsPlatform")
    if windows is None:
        windows = ElementTree.SubElement(config, f"{tag}WindowsPlatform")
    settings = {"WindowsSdkVersion": get_windows_sdk_version(major, minor)}
    if major == 4 and 20 <= minor <= 27:
        if minor <= 26:
            settings["Compiler"] = "VisualStudio2017" if minor <= 21 else "VisualStudio2019"
        if minor <= 22:
            # PhysX still includes <typeinfo.h>, which v141 provides.
            settings["CompilerVersion"] = "14.16.27023"
        else:
            # Newer MSVC releases flag SteamVR's discarded nodiscard result in UE 4.24–4.27.
            # UE 4.24–4.26 look up the v142 cl.exe product version.
            settings["CompilerVersion"] = "14.29.30159" if 24 <= minor <= 26 else "14.29.30133"

    updates = {name: value for name, value in settings.items() if windows.find(f"{tag}{name}") is None}
    for name, old_value in (("CompilerVersion", "14.29.30133"), ("WindowsSdkVersion", "10.0.22621.0")):
        value = settings.get(name)
        if value not in (None, old_value) and windows.findtext(f"{tag}{name}") == old_value:
            updates[name] = value
    if not updates:
        return

    for name, value in updates.items():
        setting = windows.find(f"{tag}{name}")
        if setting is None:
            setting = ElementTree.SubElement(windows, f"{tag}{name}")
        setting.text = value
    ElementTree.register_namespace("", namespace)
    ElementTree.indent(config, space="  ")
    config_path.parent.mkdir(parents=True, exist_ok=True)
    config_path.write_bytes(ElementTree.tostring(config, encoding="utf-8", xml_declaration=True))
