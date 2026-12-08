import json
import logging
import shutil
import sys
from pathlib import Path
from xml.etree import ElementTree

from upg.build.get_ubt_env import get_ubt_env
from upg.write_project_files.get_build_cs import get_build_cs
from upg.write_project_files.get_metadata_harness_h import get_metadata_harness_h
from upg.write_project_files.get_target_cs import get_target_cs
from upg.write_project_files.get_uproject import get_uproject
from upg.write_project_files.get_metadata_analysis import get_metadata_analysis
from utility import execute

def write_project_files(major: int, minor: int, patch: int, intermediate_dir: Path, headers: list[str], modules: list[str]):
    unreal_root = intermediate_dir / "UnrealEngine" #todo pass in git root
    project_root = intermediate_dir / "MetadataHarness"
    uproject = project_root / "MetadataHarness.uproject"
    project_sources = project_root / "Source" / "MetadataHarness"
    target_cs = project_root / "Source" / "MetadataHarness.Target.cs"
    build_cs = project_sources / "MetadataHarness.Build.cs"
    harness_header = project_sources / "MetadataHarness.h"
    harness_cpp = project_sources / "MetadataHarness.cpp"
    analysis_cpp = project_sources / "MetadataAnalysis.cpp"

    proj_str = f"{major}{minor}{patch}{headers}{modules}"

    # UnrealHeaderTool needs the SDK even when it builds as a separate target.
    if (major, minor) <= (5, 3) and sys.platform == "win32":
        write_windows_sdk_config(unreal_root)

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
        build_cs_file.write(get_build_cs(major, minor, patch, modules))

    with open(harness_header, "w", encoding="utf-8") as harness_header_file:
        harness_header_file.write(get_metadata_harness_h(major, minor))

    with open(harness_cpp, "w", encoding="utf-8") as harness_cpp_file:
        harness_cpp_file.write("""
            #include "MetadataHarness.h"
            IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, MetadataHarness, "MetadataHarness");
        """)

    with open(analysis_cpp, "w", encoding="utf-8") as analysis_cpp_file:
        analysis_cpp_file.write(get_metadata_analysis(major, minor, patch, headers))

    generate_project_files_script = unreal_root / f"GenerateProjectFiles.{"bat" if sys.platform == "win32" else "sh"}"

    execute([generate_project_files_script, f"-project={uproject}", "-game", "engine"],
            addl_env=get_ubt_env() if major == 5 else None)

    with open(project_root / ".proj", "w", encoding="utf-8") as project_made_file:
        project_made_file.write(proj_str)

    return uproject


def write_windows_sdk_config(unreal_root: Path) -> None:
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
    if windows.find(f"{tag}WindowsSdkVersion") is not None:
        return

    ElementTree.SubElement(windows, f"{tag}WindowsSdkVersion").text = "10.0.22621.0"
    ElementTree.register_namespace("", namespace)
    ElementTree.indent(config, space="  ")
    config_path.parent.mkdir(parents=True, exist_ok=True)
    config_path.write_bytes(ElementTree.tostring(config, encoding="utf-8", xml_declaration=True))
