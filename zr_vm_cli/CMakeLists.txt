include(${CMAKE_SOURCE_DIR}/zr_vm_common/CommonMacros.cmake)
set(zr_curr_module_name "zr_vm_cli")

zr_declare_executable(${zr_curr_module_name} ON)

set(zr_curr_module_exec ${zr_curr_module_name}_executable)

target_include_directories(${zr_curr_module_exec} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(${zr_curr_module_exec} PRIVATE
        ZR_VM_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
)
# TODO: 当前 CLI 首方源码未读取 SOURCE_ROOT 或下面的 HOST_* 编译定义；
# 核查嵌入/外部构建消费者后，再决定是否保留这组主机环境注入。

find_package(Threads REQUIRED)
target_link_libraries(${zr_curr_module_exec} PRIVATE Threads::Threads zr_vm_strict_runtime)

if (WIN32)
    file(TO_CMAKE_PATH "${CMAKE_C_COMPILER}" zr_vm_host_c_compiler)
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_HOST_C_COMPILER="${zr_vm_host_c_compiler}"
    )

    find_program(zr_vm_host_llvm_tool NAMES clang-cl clang)
    if (NOT zr_vm_host_llvm_tool AND zr_vm_host_c_compiler MATCHES "/VC/Tools/MSVC/")
        string(REGEX REPLACE
                "/VC/Tools/MSVC/[^/]+/bin/Host[^/]+/[^/]+/cl\\.exe$"
                "/VC/Tools/Llvm/x64/bin/clang-cl.exe"
                zr_vm_derived_llvm_tool
                "${zr_vm_host_c_compiler}")
        if (EXISTS "${zr_vm_derived_llvm_tool}")
            set(zr_vm_host_llvm_tool "${zr_vm_derived_llvm_tool}")
        endif ()
    endif ()

    if (zr_vm_host_llvm_tool)
        file(TO_CMAKE_PATH "${zr_vm_host_llvm_tool}" zr_vm_host_llvm_tool)
        target_compile_definitions(${zr_curr_module_exec} PRIVATE
                ZR_VM_HOST_LLVM_TOOL="${zr_vm_host_llvm_tool}"
        )
    endif ()
endif ()

zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_core")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_library")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_ffi")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_math")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_system")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_iteration")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_container")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_parser")
zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_testing")

if (TARGET zr_vm_lib_network_shared OR TARGET zr_vm_lib_network_static)
    zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_lib_network")
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_HAS_NETWORK_MODULE=1
    )
endif ()

if (TARGET zr_vm_thread_shared OR TARGET zr_vm_thread_static)
    zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_thread")
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_HAS_THREAD_MODULE=1
    )
endif ()

set(zr_vm_cli_has_debug_agent OFF)
if (TARGET zr_vm_lib_network_shared AND TARGET zr_vm_debug_shared)
    set(zr_vm_cli_has_debug_agent ON)
elseif (TARGET zr_vm_lib_network_static AND TARGET zr_vm_debug_static)
    set(zr_vm_cli_has_debug_agent ON)
endif ()

if (zr_vm_cli_has_debug_agent)
    zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_debug")
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_CLI_HAS_DEBUG_AGENT=1
    )
endif ()

if (BUILD_SHARED_LIB)
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_HOST_LIB_DIR="$<TARGET_LINKER_FILE_DIR:zr_vm_library_shared>"
    )
elseif (BUILD_STATIC_LIB)
    target_compile_definitions(${zr_curr_module_exec} PRIVATE
            ZR_VM_HOST_LIB_DIR="${CMAKE_BINARY_DIR}/lib"
    )
endif ()

install(TARGETS ${zr_curr_module_exec}
        ARCHIVE DESTINATION exec
        LIBRARY DESTINATION exec)

# Keep the legacy executable for build scripts and embedders. Both installed
# names run exactly the same dispatcher, including in multi-config builds.
add_custom_command(TARGET ${zr_curr_module_exec} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${zr_curr_module_exec}>"
                "$<TARGET_FILE_DIR:${zr_curr_module_exec}>/zr${CMAKE_EXECUTABLE_SUFFIX}" VERBATIM)
install(PROGRAMS "$<TARGET_FILE:${zr_curr_module_exec}>" DESTINATION bin RENAME "zr${CMAKE_EXECUTABLE_SUFFIX}")

set(zr_cache_linkage static)
if(BUILD_SHARED_LIB)
    set(zr_cache_linkage shared)
endif()
set(zr_cache_header "${CMAKE_CURRENT_BINARY_DIR}/cache-id/$<CONFIG>/zr_cache_build.h")
add_custom_command(OUTPUT "${zr_cache_header}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/cache-id/$<CONFIG>"
    COMMAND ${CMAKE_COMMAND} "-Dout=${zr_cache_header}" "-Dconfig=$<CONFIG>"
        "-Dos=${CMAKE_SYSTEM_NAME}" "-Darch=${CMAKE_SYSTEM_PROCESSOR}"
        "-Dparser=$<TARGET_FILE:zr_vm_parser_${zr_cache_linkage}>"
        "-Dcore=$<TARGET_FILE:zr_vm_core_${zr_cache_linkage}>"
        "-Dlibrary=$<TARGET_FILE:zr_vm_library_${zr_cache_linkage}>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cache_build_id.cmake"
    DEPENDS zr_vm_parser_${zr_cache_linkage} zr_vm_core_${zr_cache_linkage} zr_vm_library_${zr_cache_linkage}
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/cache_build_id.cmake" VERBATIM)
add_custom_target(zr_vm_cli_cache_identity DEPENDS "${zr_cache_header}")
add_dependencies(${zr_curr_module_exec} zr_vm_cli_cache_identity)
target_include_directories(${zr_curr_module_exec} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/cache-id/$<CONFIG>")

target_compile_definitions(${zr_curr_module_exec} PRIVATE ZR_CLI_STANDALONE_RUN=1)
