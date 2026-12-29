include(${CMAKE_SOURCE_DIR}/zr_vm_common/CommonMacros.cmake)
set(zr_curr_module_name "zr_vm_cli")

zr_declare_executable(${zr_curr_module_name} ON)

set(zr_curr_module_exec ${zr_curr_module_name}_executable)

set(zr_pkg_script "${CMAKE_SOURCE_DIR}/scripts/packages/zr_package.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${zr_pkg_script}")
file(READ "${zr_pkg_script}" zr_pkg_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," zr_pkg_bytes "${zr_pkg_hex}")
string(REPLACE "0x0a," "0x0a,\n" zr_pkg_bytes "${zr_pkg_bytes}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/zr_package_bytes.h" "static const unsigned char zr_package_bytes[] = {${zr_pkg_bytes}};\n")
target_include_directories(${zr_curr_module_exec} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(${zr_curr_module_exec} PRIVATE
        ZR_VM_SOURCE_ROOT="${CMAKE_SOURCE_DIR}"
)
# TODO: 当前 CLI 首方源码未读取 SOURCE_ROOT 或下面的 HOST_* 编译定义；
# 核查嵌入/外部构建消费者后，再决定是否保留这组主机环境注入。

find_package(Threads REQUIRED)
target_link_libraries(${zr_curr_module_exec} PRIVATE Threads::Threads zr_vm_strict_runtime)

# The CLI accepts UTF-8 source and paths, including arguments supplied through
# the Windows Unicode process command line. Set the CRT process code page.
if (MSVC)
    target_sources(${zr_curr_module_exec} PRIVATE windows/utf8.manifest)
endif ()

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

if (BUILD_LANGUAGE_SERVER AND (TARGET zr_vm_language_server_shared OR TARGET zr_vm_language_server_static))
    zr_link_library_for_executable(${zr_curr_module_name} "zr_vm_language_server")
    target_compile_definitions(${zr_curr_module_exec} PRIVATE ZR_VM_CLI_HAS_LANGUAGE_SERVER=1)
    target_include_directories(${zr_curr_module_exec} PRIVATE
            ${CMAKE_SOURCE_DIR}/zr_vm_language_server/src/zr_vm_language_server)
endif ()

if (WIN32)
    target_link_libraries(${zr_curr_module_exec} PRIVATE winhttp)
endif ()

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

if(UNIX AND NOT DEFINED CMAKE_INSTALL_RPATH)
    if(APPLE)
        set(zr_cli_install_rpath "@loader_path/../lib")
    else()
        set(zr_cli_install_rpath "$ORIGIN/../lib")
    endif()
    set_target_properties(${zr_curr_module_exec} PROPERTIES INSTALL_RPATH "${zr_cli_install_rpath}")
endif()
install(TARGETS ${zr_curr_module_exec} RUNTIME DESTINATION bin)

# Keep the legacy executable for build scripts and embedders. Both installed
# names run exactly the same dispatcher, including in multi-config builds.
add_custom_command(TARGET ${zr_curr_module_exec} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:${zr_curr_module_exec}>"
                "$<TARGET_FILE_DIR:${zr_curr_module_exec}>/zr${CMAKE_EXECUTABLE_SUFFIX}" VERBATIM)
# Use the installed executable, after CMake has replaced its build-tree rpath.
install(CODE "
    set(bin_dir \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/bin\")
    execute_process(COMMAND \"${CMAKE_COMMAND}\" -E copy_if_different
        \"\${bin_dir}/$<TARGET_FILE_NAME:${zr_curr_module_exec}>\" \"\${bin_dir}/zr${CMAKE_EXECUTABLE_SUFFIX}\"
        COMMAND_ERROR_IS_FATAL ANY)
    list(APPEND CMAKE_INSTALL_MANIFEST_FILES \"\${CMAKE_INSTALL_PREFIX}/bin/zr${CMAKE_EXECUTABLE_SUFFIX}\")
")

if(BUILD_STATIC_LIB)
    zr_cache_target(${zr_curr_module_exec} static)
else()
    zr_cache_target(${zr_curr_module_exec} shared)
endif()

target_compile_definitions(${zr_curr_module_exec} PRIVATE ZR_CLI_STANDALONE_RUN=1)

# An engine's own modules, for a compiler that can't load them as shared libraries. The
# files define TZrBool ZrCli_RegisterHostModules(SZrGlobalState *global).
set(ZR_CLI_HOST_SOURCES "" CACHE STRING "C files that register an engine's native modules, separated by semicolons")
if (ZR_CLI_HOST_SOURCES)
    target_sources(${zr_curr_module_exec} PRIVATE ${ZR_CLI_HOST_SOURCES})
    target_compile_definitions(${zr_curr_module_exec} PRIVATE ZR_CLI_HAS_HOST_MODULES=1)
endif ()

if (EMSCRIPTEN)
    # A Node program that compiles scripts for 32-bit pointers and reads the real disk.
    target_link_options(${zr_curr_module_exec} PRIVATE
            "SHELL:-s ENVIRONMENT=node"
            "SHELL:-s NODERAWFS=1"
            "SHELL:-s EXIT_RUNTIME=1"
            "SHELL:-s ALLOW_MEMORY_GROWTH=1"
            "SHELL:-s STACK_SIZE=4194304")
endif ()

if (MSVC)
    # Compiled functions call each other on the native stack. Windows gives a program 1 MB unless it asks for more.
    target_link_options(${zr_curr_module_exec} PRIVATE /STACK:8388608)
endif ()

if (TARGET zr_vm_jit)
    target_link_libraries(${zr_curr_module_exec} PRIVATE zr_vm_jit)
    target_compile_definitions(${zr_curr_module_exec} PRIVATE ZR_CLI_HAS_JIT=1)
endif ()
