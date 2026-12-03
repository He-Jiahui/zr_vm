---
related_code:
  - zr_vm_lib_system/include/zr_vm_lib_system/data_providers.h
implementation_files:
  - zr_vm_lib_system/src/zr_vm_lib_system/data/data_providers.c
plan_sources:
  - docs/wiki/03-modules/index.md
tests:
  - tests/cmake/run_data_providers.cmake
  - tests/library/test_official_provider_convergence.c
doc_type: module
---

# Clocks, randomness, encoding and JSON

Import `zr.clock` for integer millisecond timestamps. `unixMilliseconds()` is wall time and can jump; subtract two `monotonicMilliseconds()` readings in one process for elapsed time. `zr.task.delay(turns)` counts scheduler turns; it is not a clock or a sleep in milliseconds.

`zr.random.next(seed)` returns the next Park–Miller value (multiplier 48271); pass the result back as the next seed. Valid states are 1 through 2147483646. For secrets use `secureBytes(count)`, which returns an `int[]` of octets from the OS generator and fails if that generator is unavailable. It does not substitute seeded output.

`zr.encoding.encodeUtf8(text)` and `encodeUtf16LE(text)` return octets; `decodeUtf8(bytes)` and `decodeUtf16LE(bytes)` perform the inverse. UTF-16 uses little endian with no implicit BOM. Embedded zero and supplementary scalars round trip. Odd byte counts, lone surrogates, malformed UTF-8 and out-of-range octets are errors.

`zr.json.compact(document)` parses a complete cJSON document and returns compact JSON. `member(document,key)` returns the first matching member as JSON text or VM null if absent; an explicit JSON null returns the string `null`. `quote(text)` serializes a string. Numbers use the vendored parser's binary64 precision; do not round-trip exact large integers through it. NUL keys/strings and escaped NUL are rejected. The module does not reflect arbitrary VM objects.

Regex and TLS belong in host-provided native modules. A regex provider should expose `compile(pattern, options)` and bounded `match(input)`, state Unicode/index units, and distinguish invalid patterns from no match. A TLS provider should expose `connect(host,port,trust)`, `read`, `write`, and `close`; it must verify the peer and hostname and return distinct verification/transport errors. Plain `zr.network` sockets provide neither TLS nor peer verification. These host interfaces are guidance, not installed modules.
