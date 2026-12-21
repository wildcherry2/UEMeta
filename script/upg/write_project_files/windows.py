import logging
from pathlib import Path
from xml.etree import ElementTree

from upg._toolchain.common import base_ubt_env
from upg._toolchain.windows import get_ubt_env, get_windows_command, get_windows_sdk_version
from utility import execute

from .common import write_harness_sources

__all__ = ["write_project_files"]


def write_project_files(major: int, minor: int, patch: int, unreal_root: Path, headers: list[str],
                        modules: list[str], inject_vars_script: Path | str | None, additional_project_statements: str) -> Path:
    version = (major, minor)
    if version < (4, 0):
        raise ValueError(f"Unsupported Unreal project version {major}.{minor}.{patch}.")

    if major == 4 and 6 <= minor <= 19:
        _patch_ue4_windows(unreal_root, minor)
    if (4, 20) <= version <= (5, 3):
        # UnrealHeaderTool can build as a separate target.
        _write_windows_build_config(unreal_root, major, minor)

    uproject, marker_contents = write_harness_sources(major, minor, patch, unreal_root, headers, modules, additional_project_statements)
    if marker_contents is None:
        return uproject

    script = unreal_root / "GenerateProjectFiles.bat"
    engine_arg = "-engine" if major == 4 else "engine"
    args = [str(script), f"-project={uproject}", "-game", engine_arg]
    env = get_ubt_env(major, minor) if major == 4 else base_ubt_env()
    if inject_vars_script is None:
        execute(args, addl_env=env)
    else:
        command = get_windows_command(args, inject_vars_script)
        execute(command, cwd=unreal_root, shell=True, addl_env=env)

    (uproject.parent / ".proj").write_text(marker_contents)
    return uproject


def _write_windows_build_config(unreal_root: Path, major: int, minor: int) -> None:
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
    if major == 4:
        if 20 <= minor <= 21:
            settings["Compiler"] = "VisualStudio2017"
        elif 22 <= minor <= 26:
            settings["Compiler"] = "VisualStudio2019"

        if 20 <= minor <= 22:
            # PhysX still includes <typeinfo.h>, which v141 provides.
            settings["CompilerVersion"] = "14.16.27023"
        elif 24 <= minor <= 26:
            # UE 4.24–4.26 look up the v142 cl.exe product version.
            settings["CompilerVersion"] = "14.29.30159"
        elif minor in (23, 27):
            settings["CompilerVersion"] = "14.29.30133"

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


def _patch_ue4_windows(unreal_root: Path, minor: int) -> None:
    source = unreal_root / "Engine/Source"
    ubt = source / "Programs/UnrealBuildTool"
    if 11 <= minor <= 19:
        windows = ubt / ("Platform/Windows" if minor >= 18 else "Windows")
        _patch_ucrt_selector(windows / "VCEnvironment.cs", minor)
        if minor <= 12:
            _patch_vs2015_lookup(windows / "UEBuildWindows.cs")
        if minor >= 16:
            _patch_file(source / "Runtime/Core/Public/Templates/Tuple.h",
                       "#if defined(_MSC_VER) && !defined(__INTEL_COMPILER)",
                       "#if defined(_MSC_VER) && !defined(__clang__) && !defined(__INTEL_COMPILER)")
    elif 6 <= minor <= 10:
        _patch_legacy_pch(ubt, minor)
        _patch_legacy_icu(source, minor)
        if minor <= 7:
            _patch_legacy_http(source)
        if minor == 10:
            _patch_ue410_sdk(ubt / "Windows/VCEnvironment.cs")


def _patch_ucrt_selector(path: Path, minor: int) -> None:
    directories = "IncludeDir.EnumerateDirectories()" if minor <= 14 else "IncludeDirs"
    has_ucrt = r"""n.Name.All(s => (s >= '0' && s <= '9') || s == '.') && Directory.Exists(n.FullName + "\\ucrt")"""
    old = f"{directories}.OrderBy(x => x.Name).LastOrDefault(n => {has_ucrt})"
    new = (f"{directories}.Where(n => {has_ucrt})\n"
           "                    .Where(n => new Version(n.Name) <= new Version(10, 0, 19041, 0))\n"
           "                    .OrderBy(n => new Version(n.Name)).LastOrDefault()")
    _patch_file(path, old, new)
    if minor <= 14:
        _patch_file(path, f"{directories}.OrderBy(x => x.Name).LastOrDefault()", new)


def _patch_vs2015_lookup(path: Path) -> None:
    old = """if (VSPath == null)
			{
				return null;
			}

			return new DirectoryInfo(Path.Combine(VSPath, "..", "Tools")).FullName;"""
    new = """if (VSPath == null && VSVersion == 14)
			{
				string EnvPath = Environment.GetEnvironmentVariable("VS140COMNTOOLS");
				if (!String.IsNullOrEmpty(EnvPath))
				{
					return new DirectoryInfo(EnvPath).FullName;
				}
			}

			""" + old
    _patch_file(path, old, new)


def _patch_legacy_pch(ubt: Path, minor: int) -> None:
    # A separately launched UnrealHeaderTool build needs the same PCH settings.
    configuration = "BuildConfiguration.cs" if minor == 10 else "UEBuildConfiguration.cs"
    old = "public static void PostReset()\n\t\t{"
    _patch_file(ubt / "Configuration" / configuration, old, old + """
			BuildConfiguration.bUsePCHFiles = false;
			BuildConfiguration.bUseSharedPCHs = false;
""")


def _patch_legacy_icu(source: Path, minor: int) -> None:
    if minor <= 7:
        old = """			string VSVersionFolderName = "VS" + WindowsPlatform.GetVisualStudioCompilerVersionName();
			TargetSpecificPath += VSVersionFolderName + "/";"""
    else:
        old = "			EICULinkType ICULinkType = Target.IsMonolithic ? EICULinkType.Static : EICULinkType.Dynamic;"
    _patch_file(source / "ThirdParty/ICU/ICU.Build.cs", old, old + """
			// Some legacy dependency archives only provide static ICU libraries.
			if (ICULinkType == EICULinkType.Dynamic && !File.Exists(TargetSpecificPath + "lib/icudt.lib") && File.Exists(TargetSpecificPath + "lib/sicudt.lib"))
			{
				ICULinkType = EICULinkType.Static;
			}""")


def _patch_legacy_http(source: Path) -> None:
    _patch_file(source / "Runtime/Online/HTTP/HTTP.Build.cs",
               """            if (!UnrealBuildTool.UnrealBuildTool.BuildingRocket() && !UnrealBuildTool.UnrealBuildTool.RunningRocket())
            {
                AddThirdPartyPrivateStaticDependencies(Target, "libcurl");
            }""",
               "            // Windows HTTP already links WinInet. Some legacy archives omit libcurl.")


def _patch_ue410_sdk(path: Path) -> None:
    old = """Utils.SetEnvironmentVariablesFromBatchFile(VCVarsBatchFile);
			}"""
    new = old + r"""

			string UEMetaWindowsSdkDir = Environment.GetEnvironmentVariable("UEMETA_WINDOWS_SDK_10_DIR");
			string UEMetaWindowsSdkVersion = Environment.GetEnvironmentVariable("UEMETA_WINDOWS_SDK_10_VERSION");
			if (WindowsPlatform.Compiler == WindowsCompiler.VisualStudio2015 &&
				!String.IsNullOrEmpty(UEMetaWindowsSdkDir) && !String.IsNullOrEmpty(UEMetaWindowsSdkVersion))
			{
				UEMetaWindowsSdkDir = UEMetaWindowsSdkDir.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar) + Path.DirectorySeparatorChar;
				string IncludeRoot = Path.Combine(UEMetaWindowsSdkDir, "Include", UEMetaWindowsSdkVersion);
				string LibRoot = Path.Combine(UEMetaWindowsSdkDir, "Lib", UEMetaWindowsSdkVersion);
				string LibArch = bUse64BitCompiler ? "x64" : "x86";
				Environment.SetEnvironmentVariable("WindowsSdkDir", UEMetaWindowsSdkDir);
				Environment.SetEnvironmentVariable("UniversalCRTSdkDir", UEMetaWindowsSdkDir);
				Environment.SetEnvironmentVariable("WindowsSDKVersion", UEMetaWindowsSdkVersion + "\\");
				Environment.SetEnvironmentVariable("UCRTVersion", UEMetaWindowsSdkVersion);
				Environment.SetEnvironmentVariable("INCLUDE", Utils.ResolveEnvironmentVariable(
					Path.Combine(IncludeRoot, "ucrt") + ";" + Path.Combine(IncludeRoot, "shared") + ";" +
					Path.Combine(IncludeRoot, "um") + ";" + Path.Combine(IncludeRoot, "winrt") + ";%INCLUDE%"));
				string SdkLibs = Path.Combine(LibRoot, "ucrt", LibArch) + ";" + Path.Combine(LibRoot, "um", LibArch);
				Environment.SetEnvironmentVariable("LIB", Utils.ResolveEnvironmentVariable(SdkLibs + ";%LIB%"));
				Environment.SetEnvironmentVariable("LIBPATH", Utils.ResolveEnvironmentVariable(SdkLibs + ";%LIBPATH%"));
			}"""
    _patch_file(path, old, new)


def _patch_file(path: Path, old: str, new: str) -> None:
    # Keep the checkout's encoding and line endings.
    original = path.read_bytes()
    line_ending = "\r\n" if b"\r\n" in original else "\n"
    before = old.replace("\n", line_ending).encode("utf-8")
    after = new.replace("\n", line_ending).encode("utf-8")
    if after in original and (before in after or before not in original):
        return
    if before not in original:
        raise ValueError(f"Could not apply UE4 compatibility patch to {path}")
    path.write_bytes(original.replace(before, after))
    logging.info(f"Patched UE4 source at {path}")
