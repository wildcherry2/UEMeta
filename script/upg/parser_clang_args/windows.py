__all__ = ["get_parser_clang_args"]


def get_parser_clang_args(version: tuple[int, int, int]) -> list[str]:
    major, minor, _ = version
    if major == 4 or (major, minor) == (5, 0):
        return ["/clang:-Wno-c++11-narrowing"]
    return []
