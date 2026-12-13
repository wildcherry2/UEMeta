import hashlib
import logging
import re
import shutil
import tarfile
from pathlib import Path
from shlex import join as shell_join
from tempfile import TemporaryDirectory
from urllib.request import urlopen


VERSION = "v11_clang-5.0.0-centos7"
URL = f"https://cdn.unrealengine.com/Toolchain_Linux/native-linux-{VERSION}.tar.gz"
SHA256 = "5460bba82bbe94d674242ad6746751d35b2865ed4ea0ed997d3dcfe7c9296510"


def legacy_linux_sysroot_args(bin_dir: Path) -> list[str]:
    sysroot = bin_dir.parent
    lib_dir = sysroot / "usr/lib64"
    return [f"--sysroot={sysroot}", f"--gcc-toolchain={sysroot}", f"-B{lib_dir}"]


def patch_legacy_linux_host_includes(unreal_root: Path) -> Path:
    source = unreal_root / "Engine/Source/Programs/UnrealBuildTool/Platform/Linux/UEBuildLinux.cs"
    if not source.is_file():
        return source
    contents = source.read_text(encoding="utf-8")
    host_include = 'CompileEnvironment.IncludePaths.SystemIncludePaths.Add("/usr/include");'
    condition = 'if (String.IsNullOrEmpty(Environment.GetEnvironmentVariable("UEMETA_LEGACY_LINUX_SYSROOT")))'
    if host_include in contents and condition not in contents:
        source.write_text(contents.replace(host_include, f"{condition}\n\t\t\t\t\t{host_include}"), encoding="utf-8")
    return source


def patch_legacy_linux_clang_compatibility(unreal_root: Path, *, minor: int) -> Path:
    source = unreal_root / "Engine/Source/Programs/UnrealBuildTool/Linux/LinuxToolChain.cs"
    if not source.is_file():
        return source
    contents = source.read_text(encoding="utf-8")
    flags = ["-Wno-undefined-bool-conversion", "-Wno-ignored-qualifiers"]
    missing_flags = [flag for flag in flags if flag not in contents]
    patched = contents
    if missing_flags:
        patched = re.sub(r'(?m)^([ \t]*)Result \+= " -Wno-unused-private-field";[^\n]*',
                         lambda match: match[0] + "".join(f'\n{match[1]}Result += " {flag}";' for flag in missing_flags),
                         patched, count=1)
    if minor <= 1:
        patched = patch_ue41_linux_linker(patched)
        linux_platform = unreal_root / "Engine/Source/Runtime/Core/Public/Linux/LinuxPlatform.h"
        if linux_platform.is_file():
            platform_header = linux_platform.read_text(encoding="utf-8")
            updated = platform_header.replace("#ifdef _LINUX64", "#if defined(_LINUX64) || defined(__LP64__)")
            # UnrealHeaderTool builds with editor-only data even though it has no editor.
            updated = re.sub(r"(?m)^(#define PLATFORM_CAN_SUPPORT_EDITORONLY_DATA[ \t]+)0\b",
                             r"\g<1>1", updated)
            if updated != platform_header:
                linux_platform.write_text(updated, encoding="utf-8")
        linux_properties = linux_platform.with_name("LinuxPlatformProperties.h")
        if linux_properties.is_file():
            properties_header = linux_properties.read_text(encoding="utf-8")
            # Match the later Linux platform behavior for tools that read uncooked projects.
            updated = re.sub(r"(bool HasEditorOnlyData\s*\(\s*\)\s*\{\s*)return false;",
                             r"\g<1>return WITH_EDITORONLY_DATA != 0;", properties_header)
            updated = re.sub(r"(bool RequiresCookedData\s*\(\s*\)\s*\{\s*)return true;",
                             r"\g<1>return !HasEditorOnlyData();", updated)
            if updated != properties_header:
                linux_properties.write_text(updated, encoding="utf-8")
        linux_misc = unreal_root / "Engine/Source/Runtime/Core/Private/Linux/LinuxPlatformMisc.cpp"
        if linux_misc.is_file():
            platform_misc = linux_misc.read_text(encoding="utf-8")
            updated = platform_misc.replace("__secure_getenv(", "secure_getenv(")
            updated = updated.replace("InPath.RightChop(Root.Len()).ToLower()", "InPath.RightChop(Root.Len())")
            updated = updated.replace("// only lowercase part of the path that is under root (if we know it)",
                                      "// Preserve the spelling of paths under the engine root.")
            if updated != platform_misc:
                linux_misc.write_text(updated, encoding="utf-8")
        # The bundled Linux Vorbis archives are under lib/Linux on case-sensitive filesystems.
        vorbis = unreal_root / "Engine/Source/ThirdParty/Vorbis"
        for name in ("Vorbis.Build.cs", "VorbisFile.Build.cs"):
            rules = vorbis / name
            if rules.is_file():
                vorbis_rules = rules.read_text(encoding="utf-8")
                updated = vorbis_rules.replace('"Lib/Linux/"', '"lib/Linux/"')
                if updated != vorbis_rules:
                    rules.write_text(updated, encoding="utf-8")
    if patched != contents:
        source.write_text(patched, encoding="utf-8")

    foliage = unreal_root / "Engine/Source/Runtime/Engine/Public/InstancedFoliage.h"
    if foliage.is_file():
        contents = foliage.read_text(encoding="utf-8")
        constructor = "FFoliageMeshInfo(const FFoliageMeshInfo& Other)"
        patched = contents.replace(f"const {constructor}", constructor)
        if patched != contents:
            foliage.write_text(patched, encoding="utf-8")
    return source


def patch_ue41_linux_linker(contents: str) -> str:
    # Match the stock linker assignment so reruns and versions with a native driver need no edits.
    if "LinkAction.CommandPath = LdPath;" not in contents:
        return contents
    # The old raw linker is initialized only for cross-compiling. The native compiler driver
    # supplies the local C runtime objects and receives linker-specific arguments via -Wl.
    replacements = {
        "LinkAction.CommandPath = LdPath;":
            "LinkAction.CommandPath = CrossCompiling() ? LdPath : ClangPath;",
        'Result += " -export-dynamic";':
            'Result += CrossCompiling() ? " -export-dynamic" : " -rdynamic";',
        'Result += " -rpath=${ORIGIN}/../../../engine/binaries/linux";':
            'Result += CrossCompiling() ? " -rpath=${ORIGIN}/../../../engine/binaries/linux" : '
            '" -Wl,-rpath=${ORIGIN}/../../../Engine/Binaries/Linux";',
        'Result += " --eh-frame-hdr";':
            'Result += CrossCompiling() ? " --eh-frame-hdr" : "";',
        'Result += " -m elf_x86_64";':
            'Result += CrossCompiling() ? " -m elf_x86_64" : "";',
        'Result += " -dynamic-linker /lib64/ld-linux-x86-64.so.2";':
            'Result += CrossCompiling() ? " -dynamic-linker /lib64/ld-linux-x86-64.so.2" : "";',
        'string.Format(" @\\"{0}\\"", ResponseFile.Create(ResponseFileName, InputFileNames))':
            'string.Format(CrossCompiling() ? " @\\"{0}\\"" : " -Wl,@\\"{0}\\"", '
            'ResponseFile.Create(ResponseFileName, InputFileNames))',
        'string.Format(" --start-group")':
            '(CrossCompiling() ? " --start-group" : " -Wl,--start-group")',
        'string.Format(" --end-group")':
            '(CrossCompiling() ? " --end-group" : " -Wl,--end-group")',
        'LinkAction.CommandArguments += " -lstdc++";':
            'LinkAction.CommandArguments += CrossCompiling() ? " -lstdc++" : "";',
        'LinkAction.CommandArguments += " -lc";':
            'LinkAction.CommandArguments += CrossCompiling() ? " -lc" : "";',
    }
    for old, new in replacements.items():
        contents = contents.replace(old, new)
    return contents


def legacy_linux_driver_dir(bin_dir: Path) -> Path:
    driver = bin_dir.parent / "sysroot-driver"
    driver.mkdir(exist_ok=True)
    with TemporaryDirectory(dir=driver) as directory:
        for name in ("clang", "clang++"):
            wrapper = Path(directory) / name
            command = shell_join([str(bin_dir / name), *legacy_linux_sysroot_args(bin_dir)])
            contents = f'#!/bin/sh\nexec {command} "$@"\n'
            installed = driver / name
            if installed.is_file() and installed.read_text(encoding="utf-8") == contents:
                continue
            wrapper.write_text(contents, encoding="utf-8")
            wrapper.chmod(0o755)
            wrapper.replace(installed)
    return driver


def legacy_linux_toolchain_bin(minor: int, unreal_root: Path) -> Path | None:
    if minor > 19:
        return None
    script = unreal_root / "Engine/Build/BatchFiles/Linux/Setup.sh"
    if not script.is_file() or "clang-5.0" not in script.read_text(encoding="utf-8"):
        return None
    return unreal_root.resolve().parent / ".uemeta" / VERSION / "x86_64-unknown-linux-gnu/bin"


def install_legacy_linux_toolchain(bin_dir: Path) -> None:
    if all((bin_dir / tool).is_file() for tool in ("clang++", "ld.lld", "llvm-ar")):
        return
    sdk_dir = bin_dir.parents[1]
    sdk_dir.parent.mkdir(parents=True, exist_ok=True)
    logging.info("Downloading Epic's Clang and LLD 5.0 Linux toolchain")
    with TemporaryDirectory(dir=sdk_dir.parent) as directory:
        staging = Path(directory)
        archive = staging / "toolchain.tar.gz"
        with urlopen(URL, timeout=60) as response, archive.open("wb") as output:
            shutil.copyfileobj(response, output)
        with archive.open("rb") as source:
            if hashlib.file_digest(source, "sha256").hexdigest() != SHA256:
                raise ValueError("Epic's Clang 5.0 toolchain did not match its expected SHA-256 checksum.")
        with tarfile.open(archive) as unpack:
            unpack.extractall(staging, filter="data")
        (staging / VERSION).replace(sdk_dir)
