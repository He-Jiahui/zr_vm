#ifndef ZR_AOT_UNSUPPORTED_H
#define ZR_AOT_UNSUPPORTED_H
/* Writer policy, not an on-disk descriptor or a promise of execution parity. */
typedef enum EZrAotUnsupportedPolicy {
    ZR_AOT_UNSUPPORTED_LEGACY = 0,
    ZR_AOT_UNSUPPORTED_ERROR,
    ZR_AOT_UNSUPPORTED_WARN,
    ZR_AOT_UNSUPPORTED_FALLBACK
} EZrAotUnsupportedPolicy;
#endif
