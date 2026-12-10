import logging
from pathlib import Path


def patch_ue4_windows(unreal_root: Path, minor: int) -> None:
    source = unreal_root / "Engine/Source"
    ubt = source / "Programs/UnrealBuildTool"
    if 11 <= minor <= 19:
        windows = ubt / ("Platform/Windows" if minor >= 18 else "Windows")
        patch_ucrt_selector(windows / "VCEnvironment.cs", minor)
        if minor <= 12:
            patch_vs2015_lookup(windows / "UEBuildWindows.cs")
        if minor >= 16:
            patch_file(source / "Runtime/Core/Public/Templates/Tuple.h",
                       "#if defined(_MSC_VER) && !defined(__INTEL_COMPILER)",
                       "#if defined(_MSC_VER) && !defined(__clang__) && !defined(__INTEL_COMPILER)")
    elif 6 <= minor <= 10:
        patch_legacy_pch(ubt, minor)
        patch_legacy_icu(source, minor)
        if minor <= 7:
            patch_legacy_http(source)
        if minor == 10:
            patch_ue410_sdk(ubt / "Windows/VCEnvironment.cs")


def patch_ucrt_selector(path: Path, minor: int) -> None:
    directories = "IncludeDir.EnumerateDirectories()" if minor <= 14 else "IncludeDirs"
    has_ucrt = r"""n.Name.All(s => (s >= '0' && s <= '9') || s == '.') && Directory.Exists(n.FullName + "\\ucrt")"""
    old = f"{directories}.OrderBy(x => x.Name).LastOrDefault(n => {has_ucrt})"
    new = (f"{directories}.Where(n => {has_ucrt})\n"
           "                    .Where(n => new Version(n.Name) <= new Version(10, 0, 19041, 0))\n"
           "                    .OrderBy(n => new Version(n.Name)).LastOrDefault()")
    patch_file(path, old, new)
    if minor <= 14:
        patch_file(path, f"{directories}.OrderBy(x => x.Name).LastOrDefault()", new)


def patch_vs2015_lookup(path: Path) -> None:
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
    patch_file(path, old, new)


def patch_legacy_pch(ubt: Path, minor: int) -> None:
    # A separately launched UnrealHeaderTool build needs the same PCH settings.
    configuration = "BuildConfiguration.cs" if minor == 10 else "UEBuildConfiguration.cs"
    old = "public static void PostReset()\n\t\t{"
    patch_file(ubt / "Configuration" / configuration, old, old + """
			BuildConfiguration.bUsePCHFiles = false;
			BuildConfiguration.bUseSharedPCHs = false;
""")


def patch_legacy_icu(source: Path, minor: int) -> None:
    if minor <= 7:
        old = """			string VSVersionFolderName = "VS" + WindowsPlatform.GetVisualStudioCompilerVersionName();
			TargetSpecificPath += VSVersionFolderName + "/";"""
    else:
        old = "			EICULinkType ICULinkType = Target.IsMonolithic ? EICULinkType.Static : EICULinkType.Dynamic;"
    patch_file(source / "ThirdParty/ICU/ICU.Build.cs", old, old + """
			// Some legacy dependency archives only provide static ICU libraries.
			if (ICULinkType == EICULinkType.Dynamic && !File.Exists(TargetSpecificPath + "lib/icudt.lib") && File.Exists(TargetSpecificPath + "lib/sicudt.lib"))
			{
				ICULinkType = EICULinkType.Static;
			}""")


def patch_legacy_http(source: Path) -> None:
    patch_file(source / "Runtime/Online/HTTP/HTTP.Build.cs",
               """            if (!UnrealBuildTool.UnrealBuildTool.BuildingRocket() && !UnrealBuildTool.UnrealBuildTool.RunningRocket())
            {
                AddThirdPartyPrivateStaticDependencies(Target, "libcurl");
            }""",
               "            // Windows HTTP already links WinInet. Some legacy archives omit libcurl.")


def patch_ue410_sdk(path: Path) -> None:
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
    patch_file(path, old, new)


def patch_file(path: Path, old: str, new: str) -> None:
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
