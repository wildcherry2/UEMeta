import sys


def get_parser_clang_args(version: str) -> list[str]:
    engine_version = version.partition("-")[0].split(".")[:2]
    if sys.platform == "win32" and (engine_version[0] == "4" or engine_version == ["5", "0"]):
        return ["/clang:-Wno-c++11-narrowing"]
    return []
