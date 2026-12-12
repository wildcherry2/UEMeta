import logging
import os
from pathlib import Path

from upg import generate_compile_commands
from upg.write_compile_commands.get_parser_clang_args import get_parser_clang_args
from utility import CONFIG, generate_proto, invoke_parser_cc, invoke_parser_cache

if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    generate_proto()
    version = "4.4"
    # For UE 4.0–4.9, use the VS 2013 script at Microsoft Visual Studio 12.0\VC\vcvarsall.bat.
    # For UE 4.10–4.19, use the VS 2015 script at Microsoft Visual Studio 14.0\VC\vcvarsall.bat.
    # Use the VS 2022 script with v141 (14.16) installed for UE 4.20–4.22. Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvarsall.bat")
    # Use the VS 2022 script with v142 (14.29) installed for UE 4.23–4.27.
    # vcvarsall = Path(r"C:\Program Files (x86)\Microsoft Visual Studio 12.0\VC\vcvarsall.bat")
    # compile_commands = generate_compile_commands(version, Path("D:\\intermediate"), "Win64", "Shipping", os.getenv("PAT", ""),
    #                                             ["CoreMinimal.h", "UObject/Object.h"],
    #                                             ["Core", "CoreUObject", "Engine"], vcvarsall)
    # invoke_parser_cc(Path(r"D:\UEMeta\parser\out\win64\parser.exe"), version, compile_commands,
    #                  additional_clang_args=get_parser_clang_args(version),
    #                  enable_unreal_extensions=True,
    #                  log_level="info",
    #                  format="json",
    #                  output=Path(r"D:\intermediate\ParserOutput") / version)
    compile_commands = generate_compile_commands(version, Path.home() / "intermediate",
        "Linux","Shipping", os.getenv("PAT", ""),
        ["CoreMinimal.h", "UObject/Object.h"],["Core", "CoreUObject", "Engine"], ":",
                cleanup_container=True)

    parser = Path(__file__).resolve().parents[1] / "parser/out/linux64/parser"
    invoke_parser_cc(parser, version, compile_commands,
                    prefer_clang=True,
                    additional_clang_args=get_parser_clang_args(version, compile_commands=compile_commands),
                    enable_unreal_extensions=True,
                    log_level="info",
                    format="json",
                    output=Path(r"/mnt/d/intermediate/ParserOutput/linux64/") / version)

    #todo msvc compat flags; crash on bad flags
    #todo extract all setup files and archive somewhere
    #todo clear old git branches after switching
    #todo make exes runnable?
    #todo versions that accept msvc 2015 and 2013 need independent builds
    #todo clang abi differences also might need separate compilations if unreal doesn't force compatibility with specific versions (https://github.com/llvm/llvm-project/blob/main/clang/include/clang/Basic/ABIVersions.def)