#ifndef ZR_TEST_HOST_JIT_FIXTURE_H
#define ZR_TEST_HOST_JIT_FIXTURE_H
/* 按编译目标宏选择 optional facade 的主机架构见证。
 * 只支持 x86-64/AArch64 正向注册；没有跨架构执行。 */
static EZrHostJitArchitecture test_host_architecture(void) {
#if defined(_M_X64) || defined(__x86_64__) || defined(__amd64__)
    return ZR_HOST_JIT_ARCH_X86_64;
#elif defined(_M_ARM64) || defined(__aarch64__)
    return ZR_HOST_JIT_ARCH_AARCH64;
#else
    return ZR_HOST_JIT_ARCH_NONE;
#endif
}

/* 按传入平台构造 optional facade 目标，正向场景使用 HOST，末尾以 ANDROID 检查拒绝。
 * pointerSize 来自 sizeof(void*)；endianness 固定 little-endian；无系统目标探测。 */
static SZrHostJitTargetContract test_target(EZrHostJitPlatform platform) {
    SZrHostJitTargetContract target;
    memset(&target, 0, sizeof(target));
    target.schemaVersion = ZR_HOST_JIT_CONTRACT_SCHEMA_VERSION;
    target.architecture = test_host_architecture();
    target.platform = platform;
    target.pointerSize = (TZrUInt32)sizeof(void *);
    target.endianness = ZR_HOST_JIT_ENDIAN_LITTLE;
    target.abiVersion = ZR_EXECUTION_CONTRACT_ABI_VERSION;
    target.targetTripleHash = 1001u;
    target.layoutHash = 1002u;
    return target;
}

/* 为 optional facade 准备四图已注册的发布事实，与 maps 使用相同固定 hash。
 * 只有元数据；注册和记录发布不证明可执行入口存在。 */
static SZrHostJitPublicationFacts test_publication(void) {
    SZrHostJitPublicationFacts facts;
    memset(&facts, 0, sizeof(facts));
    facts.target = test_target(ZR_HOST_JIT_PLATFORM_HOST);
    facts.flags = ZR_HOST_JIT_PUBLICATION_FLAG_MACHINE_CODE |
                  ZR_HOST_JIT_PUBLICATION_FLAG_WX;
    facts.registrationFlags = ZR_HOST_JIT_REGISTRATION_ROOTS |
                              ZR_HOST_JIT_REGISTRATION_UNWIND |
                              ZR_HOST_JIT_REGISTRATION_DEBUG |
                              ZR_HOST_JIT_REGISTRATION_DEOPT;
    facts.operationMask = ZR_HOST_JIT_OPERATION_TYPED_SCALAR |
                          ZR_HOST_JIT_OPERATION_CONTROL |
                          ZR_HOST_JIT_OPERATION_DIRECT_CALL |
                          ZR_HOST_JIT_OPERATION_SIMPLE_MEMBER |
                          ZR_HOST_JIT_OPERATION_ARRAY;
    facts.signatureHash = 2001u;
    facts.layoutHash = 1002u;
    facts.abiHash = 2002u;
    facts.gcMapHash = 3001u;
    facts.unwindMapHash = 3002u;
    facts.debugMapHash = 3003u;
    facts.deoptMapHash = 3004u;
    facts.codeSize = 64u;
    facts.codeIdentity = 4001u;
    return facts;
}

/* 为 facade 构造四类计数、hash 和 frame layout 的一致声明。
 * 每类计数仅为一；没有实际读取或验证状态图条目。 */
static SZrJitStateMapFacts test_maps(void) {
    SZrJitStateMapFacts maps;
    memset(&maps, 0, sizeof(maps));
    maps.schemaVersion = ZR_JIT_HOST_SCHEMA_VERSION;
    maps.registrationFlags = ZR_JIT_HOST_MAP_KNOWN_MASK;
    maps.rootEntryCount = 1u;
    maps.unwindEntryCount = 1u;
    maps.debugEntryCount = 1u;
    maps.deoptEntryCount = 1u;
    /* The publication proof carries the canonical hashes for these maps. */
    maps.rootMapHash = 3001u;
    maps.unwindMapHash = 3002u;
    maps.debugMapHash = 3003u;
    maps.deoptMapHash = 3004u;
    maps.frameLayoutHash = 1002u;
    return maps;
}

#endif
