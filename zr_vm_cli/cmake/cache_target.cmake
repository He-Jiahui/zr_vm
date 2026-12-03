# Each native consumer must fingerprint the libraries it actually links. The
# CLI prefers static when both variants exist; LSP variants select separately.
function(zr_cache_target target linkage)
    set(dir "${CMAKE_BINARY_DIR}/cache-id/${linkage}/$<CONFIG>")
    set(header "${dir}/zr_cache_build.h")
    if(NOT TARGET zr_cache_identity_${linkage})
        set(script "${CMAKE_SOURCE_DIR}/zr_vm_cli/cmake/cache_build_id.cmake")
        add_custom_command(OUTPUT "${header}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
            COMMAND ${CMAKE_COMMAND} "-Dout=${header}" "-Dconfig=$<CONFIG>"
                "-Dos=${CMAKE_SYSTEM_NAME}" "-Darch=${CMAKE_SYSTEM_PROCESSOR}"
                "-Dparser=$<TARGET_FILE:zr_vm_parser_${linkage}>"
                "-Dcore=$<TARGET_FILE:zr_vm_core_${linkage}>"
                "-Dlibrary=$<TARGET_FILE:zr_vm_library_${linkage}>" -P "${script}"
            DEPENDS zr_vm_parser_${linkage} zr_vm_core_${linkage} zr_vm_library_${linkage} "${script}" VERBATIM)
        add_custom_target(zr_cache_identity_${linkage} DEPENDS "${header}")
    endif()
    add_dependencies(${target} zr_cache_identity_${linkage})
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()
