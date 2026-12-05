#include "libcrypto.h"

#include <dlfcn.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace ffxvk {
namespace {
// Resolve every function from one library; leave the table empty when any is missing.
bool resolve(void* lib, Crypto& c) {
    bool complete = true;
#define FFXVK_CRYPTO_RESOLVE(name) \
    complete = (c.name = reinterpret_cast<decltype(c.name)>(dlsym(lib, #name))) && complete;
    FFXVK_CRYPTO_FUNCTIONS(FFXVK_CRYPTO_RESOLVE)
#undef FFXVK_CRYPTO_RESOLVE
    c.ASN1_STRING_length = reinterpret_cast<decltype(c.ASN1_STRING_length)>(dlsym(lib, "ASN1_STRING_get_length"));
    if (!c.ASN1_STRING_length) c.ASN1_STRING_length = reinterpret_cast<decltype(c.ASN1_STRING_length)>(dlsym(lib, "ASN1_STRING_length"));
    return complete && c.ASN1_STRING_length;
}

const Crypto* load() {
    static Crypto c;
    std::vector<std::string> names;
    if (const char* chosen = std::getenv("FFXVK_LIBCRYPTO"); chosen && *chosen) names.push_back(chosen);
    for (const char* soname : {"libcrypto.so.4", "libcrypto.so.3", "libcrypto.so.1.1"}) names.push_back(soname);
    const bool debug = std::getenv("FFXVK_DEBUG") != nullptr;
    for (const auto& name : names) {
        void* lib = dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!lib) continue;
        if (!resolve(lib, c)) {
            if (debug) std::fprintf(stderr, "ffx-vk-linux: %s lacks functions the signature checks use; skipped\n", name.c_str());
            c = {};
            dlclose(lib);
            continue;
        }
        if (debug) {
            const auto version = reinterpret_cast<const char* (*)(int)>(dlsym(lib, "OpenSSL_version"));
            std::fprintf(stderr, "ffx-vk-linux: signatures checked with %s (%s)\n", name.c_str(), version ? version(0) : "?");
        }
        return &c;   // (kept loaded for the life of the process)
    }
    std::fprintf(stderr, "ffx-vk-linux: no OpenSSL libcrypto (libcrypto.so.4, .so.3 or .so.1.1) found: "
                         "the SDK DLLs' signatures cannot be checked, so amdvkffx64.dll declines to serve them\n");
    return nullptr;
}
} // namespace

const Crypto* crypto() {
    static const Crypto* loaded = load();
    return loaded;
}

} // namespace ffxvk
