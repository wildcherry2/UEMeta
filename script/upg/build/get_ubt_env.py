def get_ubt_env() -> dict[str, str]:
    return {"MSBUILDDISABLENODEREUSE": "1", "UseSharedCompilation": "false"}
