
def get_metadata_analysis(major: int, minor: int, patch: int, include_list: list[str]):
    includes = "".join(f'#include "{header.replace("\\", "/")}"\n' for header in include_list)
    if major == 4 and minor <= 14:
        includes = includes.replace("CoreMinimal.h", "Core.h")
        if minor < 14:
            includes = includes.replace("UObject/Object.h", "CoreUObject.h")
    return f'#include "MetadataHarness.h"\n{includes}'
