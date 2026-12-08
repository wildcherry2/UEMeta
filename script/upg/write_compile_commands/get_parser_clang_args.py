import sys


def get_parser_clang_args(version: str) -> list[str]:
    if sys.platform == "win32" and version.partition("-")[0].split(".")[:2] == ["5", "0"]:
        return ["/clang:-Wno-c++11-narrowing"]
    return []
