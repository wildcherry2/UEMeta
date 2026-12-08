import logging
from pathlib import Path

from upg import generate_compile_commands
from upg.write_compile_commands.get_parser_clang_args import get_parser_clang_args
from utility import CONFIG, generate_proto, invoke_parser_cc, invoke_parser_cache

if __name__ == "__main__":
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    generate_proto()
    version = "5.7"
    compile_commands = generate_compile_commands(version, Path("D:\\intermediate"), "Win64", "Shipping", "",
                                                ["CoreMinimal.h", "UObject/Object.h"],
                                                ["Core", "CoreUObject", "Engine"], Path("C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\VC\\Auxiliary\\Build\\vcvarsall.bat"))
    invoke_parser_cc(Path(r"D:\UEMeta\parser\out\parser.exe"), version, compile_commands,
                     additional_clang_args=get_parser_clang_args(version),
                     enable_unreal_extensions=True,
                     log_level="info",
                     format="json",
                     output=Path(r"D:\intermediate\ParserOutput") / version)