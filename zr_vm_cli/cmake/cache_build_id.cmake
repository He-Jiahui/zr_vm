# Hash the libraries actually linked into this configuration, including local
# or untagged compiler changes. This does not rely on a clean Git checkout.
set(identity "zr-cache-schema-1:${os}:${arch}:${config}")
foreach(lib IN ITEMS parser core library)
    file(SHA256 "${${lib}}" digest)
    string(APPEND identity ":${digest}")
endforeach()
string(SHA256 build_id "${identity}")
string(TOLOWER "${os}" os)
string(TOLOWER "${arch}" arch)
string(TOLOWER "${config}" config)
file(WRITE "${out}.tmp" "#define ZR_CACHE_BUILD_ID \"${build_id}\"\n#define ZR_CACHE_OS \"${os}\"\n#define ZR_CACHE_ARCH \"${arch}\"\n#define ZR_CACHE_CONFIG \"${config}\"\n")
file(RENAME "${out}.tmp" "${out}")
