import logging
import os
import sys
from pathlib import Path

from upg import generate_compile_commands
from upg.parser_clang_args import get_parser_clang_args
from utility import generate_proto, invoke_parser_cc
from aob import resolve_aobs

if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    generate_proto()
    version = "5.1"
    parser_dir = Path(__file__).resolve().parents[1] / "parser/out"
    headers = ["Core.h", "UObject/Object.h", "Engine/NetConnection.h", "IO/IoDispatcher.h", "Engine/Engine.h"]
    modules = ["Core", "CoreUObject", "Engine"]
    aps = "void ProcessLocalScriptFunction(UObject* Context, FFrame& Stack, RESULT_DECL);"
    pat = os.getenv("PAT", "")
    if sys.platform == "win32":
        # For UE 4.0–4.9, use the VS 2013 script at Microsoft Visual Studio 12.0\VC\vcvarsall.bat.
        # For UE 4.10–4.19, use the VS 2015 script at Microsoft Visual Studio 14.0\VC\vcvarsall.bat.
        # Use the VS 2022 script with v141 (14.16) installed for UE 4.20–4.22.
        # Use the VS 2022 script with v142 (14.29) installed for UE 4.23–4.27.
        vcvarsall = Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat")
        intermediate_dir = Path(r"D:\intermediate")
        compile_commands = generate_compile_commands(version, intermediate_dir, "Win64", "Shipping", pat,
                                                     headers, modules, vcvarsall, additional_project_statements=aps)
        parser = parser_dir / "win64/parser.exe"
        output = intermediate_dir / "ParserOutput"
    else:
        compile_commands = generate_compile_commands(version, Path.home() / "intermediate", "Linux", "Shipping", pat,
                                                     headers, modules, ":", cleanup_container=True, additional_project_statements=aps)
        parser = parser_dir / "linux64/parser"
        output = Path("/mnt/d/intermediate/ParserOutput/linux64/")

    invoke_parser_cc(parser, version, compile_commands,
                    prefer_clang=sys.platform == "linux",
                    additional_clang_args=get_parser_clang_args(version, compile_commands=compile_commands),
                    enable_unreal_extensions=True,
                    log_level="info",
                    format="json",
                    output=output / sys.platform / version,
                    whitelist_subpath=[intermediate_dir / "UnrealEngine" / "Engine" / "Source" / "Runtime",
                                       intermediate_dir / "UnrealEngine" / "Engine" / "Intermediate",
                                       intermediate_dir / "MetadataHarness"])
    resolved = resolve_aobs(mangled_targets_path=Path(r"D:\intermediate\ParserOutput\win32\4.27\mangled.targets.json"),
                            binary_path=Path(r"D:\intermediate\MetadataHarness\Binaries\Win64\MetadataHarness-Win64-Shipping.exe"),
                            debug_sym_path=Path(r"D:\intermediate\MetadataHarness\Binaries\Win64\MetadataHarness-Win64-Shipping.pdb"),
                            resolved_targets_path=(intermediate_dir / "aobs.json"))


    #todo crash on bad flags
    #todo with detailed preprocessing persistance, reparsing reflection data should be possible
    #todo extract all setup files and archive somewhere
    #todo clear old git branches after switching
    #todo make exes runnable?
    #todo allow reflection files as inputs alongside ast caches
    #todo clang abi differences also might need separate compilations if unreal doesn't force compatibility with specific versions (https://github.com/llvm/llvm-project/blob/main/clang/include/clang/Basic/ABIVersions.def)