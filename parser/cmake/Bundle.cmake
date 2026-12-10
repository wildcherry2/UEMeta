set(PARSER_BUNDLE_DIR "${PROJECT_SOURCE_DIR}/out" CACHE PATH "Root directory for platform-specific parser bundles")
if(WIN32)
    set(parser_bundle_dir "${PARSER_BUNDLE_DIR}/win64")
else()
    set(parser_bundle_dir "${PARSER_BUNDLE_DIR}/linux64")
endif()

# The pinned LLVM/Clang packages link statically on both supported platforms.
add_custom_command(TARGET parser POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${parser_bundle_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:parser>" "${parser_bundle_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
        "${llvm_prebuilt_SOURCE_DIR}/lib/clang/${LLVM_VERSION_MAJOR}" "${parser_bundle_dir}/resources"
    COMMENT "Bundling parser and Clang resources"
    VERBATIM)

if(MSVC)
    add_custom_command(TARGET parser POST_BUILD
        COMMAND "$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:${CMAKE_COMMAND};-E;copy_if_different;$<TARGET_PDB_FILE:parser>;${parser_bundle_dir}>"
        COMMAND_EXPAND_LISTS VERBATIM)
endif()
