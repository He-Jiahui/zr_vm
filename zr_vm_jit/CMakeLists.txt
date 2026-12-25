# The host facade can be built without LLVM. An explicit provider build must
# find a usable LLVM installation; do not silently run contract-only tests.
option(ZR_VM_JIT_USE_LLVM "Enable LLVM ORC scalar and tiered JIT" OFF)
# Used when the LLVM provider is off: the machine-code layer in core, shared with AOT.
# Turn both off for a metadata-only facade.
option(ZR_VM_JIT_USE_NATIVE "Compile checked integer leaves with the in-tree encoders" ON)
if (ZR_VM_JIT_USE_LLVM)
    find_package(LLVM REQUIRED CONFIG)
    # Some relocatable LLVM Windows SDKs export the build machine's absolute
    # DIA path. Repair only a missing dependency using the active VS toolchain.
    if (MSVC AND TARGET LLVMDebugInfoPDB AND DEFINED ENV{VSINSTALLDIR})
        get_target_property(zr_pdb_libs LLVMDebugInfoPDB INTERFACE_LINK_LIBRARIES)
        file(TO_CMAKE_PATH "$ENV{VSINSTALLDIR}" zr_vs_root)
        foreach(zr_dep IN LISTS zr_pdb_libs)
            if (zr_dep MATCHES "/DIA SDK/lib/([^/]+)/diaguids[.]lib$" AND NOT EXISTS "${zr_dep}")
                set(zr_dia "${zr_vs_root}/DIA SDK/lib/${CMAKE_MATCH_1}/diaguids.lib")
                if (EXISTS "${zr_dia}")
                    string(REPLACE "${zr_dep}" "${zr_dia}" zr_pdb_libs "${zr_pdb_libs}")
                    set_property(TARGET LLVMDebugInfoPDB PROPERTY INTERFACE_LINK_LIBRARIES "${zr_pdb_libs}")
                endif()
            endif()
        endforeach()
    endif()
    if (LLVM_PACKAGE_VERSION VERSION_LESS 14)
        message(FATAL_ERROR "The scalar ORC provider requires LLVM 14 or newer")
    endif()
endif()

add_library(zr_vm_jit STATIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src/orc_backend.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/jit_state_maps.cpp
        src/scalar_body.c src/scalar_provider.cpp src/tiered_bridge.c
        src/tiered_runtime.cpp src/tiered_codegen.cpp src/tiered_ssa.cpp)
add_library(zr_vm_jit::zr_vm_jit ALIAS zr_vm_jit)

# 消费者通过 C ABI 头文件调用；私有编译定义记录 package 探测结果，不等同于 provider 注册成功。
target_compile_features(zr_vm_jit PUBLIC cxx_std_17)
target_compile_definitions(zr_vm_jit PRIVATE
        ZR_VM_JIT_HAS_ORC=$<BOOL:${ZR_VM_JIT_USE_LLVM}>
        ZR_VM_JIT_HAS_NATIVE=$<BOOL:${ZR_VM_JIT_USE_NATIVE}>)
if (ZR_VM_JIT_USE_LLVM)
    find_package(Threads REQUIRED)
    target_link_libraries(zr_vm_jit PRIVATE Threads::Threads)
    target_include_directories(zr_vm_jit SYSTEM PRIVATE ${LLVM_INCLUDE_DIRS})
    if (TARGET LLVM)
        target_link_libraries(zr_vm_jit PRIVATE LLVM)
    else()
        llvm_map_components_to_libnames(zr_jit_llvm_libs orcjit irreader native passes)
        target_link_libraries(zr_vm_jit PRIVATE ${zr_jit_llvm_libs})
    endif()
endif()
set_target_properties(zr_vm_jit PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        OUTPUT_NAME zr_vm_jit)

target_include_directories(zr_vm_jit
        PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/zr_vm_core/include
        ${CMAKE_SOURCE_DIR}/zr_vm_common/include)

# 部分 core C 头在 C++ 中保留 C designated initializer 和可变字符串别名。
# 非 MSVC 编译时抑制这两类既有兼容性告警，保留其余 adapter 告警检查；
# MSVC 使用 /W4 并启用标准 C++ 异常处理。
if (MSVC)
    target_compile_options(zr_vm_jit PUBLIC "$<$<COMPILE_LANGUAGE:CXX>:/utf-8>"
                           PRIVATE /W4 "$<$<COMPILE_LANGUAGE:CXX>:/EHsc>")
else ()
    target_compile_options(zr_vm_jit PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-pedantic>
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-write-strings>)
endif ()

# core 拥有 publication 记录和 lease 计数；本库借用其 API，不复制 manager 实现。
# parser AOT IR 目标若已存在则可选链接；否则本 target 不因此拉入 parser。
if (TARGET zr_vm_parser_aot_ir)
    target_link_libraries(zr_vm_jit PRIVATE zr_vm_parser_aot_ir)
endif ()
if (TARGET zr_vm_core_static)
    target_link_libraries(zr_vm_jit PRIVATE zr_vm_core_static)
elseif (TARGET zr_vm_core_shared)
    target_link_libraries(zr_vm_jit PRIVATE zr_vm_core_shared)
else ()
    message(FATAL_ERROR "ZR_VM_ENABLE_HOST_JIT requires a core library target")
endif ()

install(TARGETS zr_vm_jit
        ARCHIVE DESTINATION lib
        LIBRARY DESTINATION lib
        RUNTIME DESTINATION bin)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/
        DESTINATION include)
