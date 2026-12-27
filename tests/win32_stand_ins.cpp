// The Windows functions a third-party DLL asks for, called the way it calls them.
#include "teb.h"
#include "win32.h"

#include <cassert>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

#define WINAPI __attribute__((ms_abi))

template <typename T> T api(const char* dll, const char* name) {
    void* p = ffxvk::standIn(dll, name);
    if (!p) std::fprintf(stderr, "no %s!%s\n", dll, name);
    assert(p);
    return reinterpret_cast<T>(p);
}

static const char* const kernel = "kernel32.dll";
static const char* const convert = "api-ms-win-crt-convert-l1-1-0.dll";
static const char* const runtime = "api-ms-win-crt-runtime-l1-1-0.dll";
static const char* const stdio = "api-ms-win-crt-stdio-l1-1-0.dll";
static void* const invalid = reinterpret_cast<void*>(intptr_t(-1));

using CreateFile = void* WINAPI (*)(const char16_t*, uint32_t, uint32_t, void*, uint32_t, uint32_t, void*);
using ReadFile = int WINAPI (*)(void*, void*, uint32_t, uint32_t*, void*);
using WriteFile = int WINAPI (*)(void*, const void*, uint32_t, uint32_t*, void*);
using HandleCall = int WINAPI (*)(void*);

static void fill(const std::filesystem::path& p) { std::ofstream(p, std::ios::trunc) << "0123456789"; }

// how many of this process's descriptors on the file a child process would inherit; found: all of them
static int inherited(const std::filesystem::path& file, int& found) {
    int count = 0;
    found = 0;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd")) {
        std::error_code error;
        if (std::filesystem::read_symlink(entry.path(), error) != file || error) continue;
        ++found;
        if (!(fcntl(std::stoi(entry.path().filename()), F_GETFD) & FD_CLOEXEC)) ++count;
    }
    return count;
}

static void vulkanByName() {
    // GetProcAddress finds in vulkan-1.dll what an import finds there
    for (const char* name : {"vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkGetPhysicalDeviceProperties2",
                             "vkGetPhysicalDeviceFeatures2", "vkGetPhysicalDeviceMemoryProperties", "vkCreateDevice"})
        assert(ffxvk::standIn("vulkan-1.dll", name));
    assert(!ffxvk::standIn("vulkan-1.dll", "vkNoSuchFunction"));
}

static void files(const std::filesystem::path& dir) {
    const auto create = api<CreateFile>(kernel, "CreateFileW");
    const auto read = api<ReadFile>(kernel, "ReadFile");
    const auto write = api<WriteFile>(kernel, "WriteFile");
    const auto close = api<HandleCall>(kernel, "CloseHandle");
    const std::filesystem::path file = dir / "kernels.bin";
    const std::u16string name = file.u16string();
    constexpr uint32_t genericRead = 0x80000000u, genericWrite = 0x40000000u, genericAll = 0x10000000u;
    constexpr uint32_t fileGenericRead = 0x120089, fileGenericWrite = 0x120116, readData = 1, appendData = 4;
    char buffer[16];
    uint32_t n = 0;

    // an open that sharing refuses leaves the file alone
    fill(file);
    void* reader = create(name.c_str(), genericRead, 1, nullptr, 3, 0, nullptr);
    assert(reader != invalid);
    for (uint32_t creation : {2u, 5u}) { // CREATE_ALWAYS, TRUNCATE_EXISTING
        assert(create(name.c_str(), genericWrite, 0, nullptr, creation, 0, nullptr) == invalid && ffxvk::lastError() == 32);
        assert(std::filesystem::file_size(file) == 10);
    }
    int found = 0;
    assert(inherited(file, found) == 0 && found == 1);
    assert(close(reader));

    // and one that is allowed empties it, for a read-only handle too
    for (uint32_t access : {genericWrite, genericRead}) {
        fill(file);
        void* h = create(name.c_str(), access, 0, nullptr, 2, 0, nullptr);
        assert(h != invalid && ffxvk::lastError() == 183);
        assert(std::filesystem::file_size(file) == 0);
        assert(close(h));
    }
    fill(file);
    assert(create(name.c_str(), genericRead, 7, nullptr, 5, 0, nullptr) == invalid && ffxvk::lastError() == 87);
    assert(std::filesystem::file_size(file) == 10);
    void* h = create(name.c_str(), genericWrite, 7, nullptr, 5, 0, nullptr);
    assert(h != invalid && std::filesystem::file_size(file) == 0);
    assert(close(h));
    assert(create(name.c_str(), genericWrite, 7, nullptr, 1, 0, nullptr) == invalid && ffxvk::lastError() == 80); // CREATE_NEW

    // every way to ask for read access reads; without it, nothing does
    fill(file);
    for (uint32_t access : {genericRead, genericAll, fileGenericRead, readData}) {
        h = create(name.c_str(), access, 7, nullptr, 3, 0, nullptr);
        assert(h != invalid);
        assert(read(h, buffer, 10, &n, nullptr) && n == 10 && !std::memcmp(buffer, "0123456789", 10));
        if (access != genericAll) assert(!write(h, "x", 1, &n, nullptr) && ffxvk::lastError() == 5);
        assert(close(h));
    }
    // sharing counts them alike
    h = create(name.c_str(), fileGenericWrite, 7, nullptr, 3, 0, nullptr);
    assert(h != invalid);
    assert(!read(h, buffer, 1, &n, nullptr) && ffxvk::lastError() == 5);
    assert(write(h, "ab", 2, &n, nullptr) && n == 2);
    assert(create(name.c_str(), readData, 1, nullptr, 3, 0, nullptr) == invalid && ffxvk::lastError() == 32);
    assert(close(h));
    h = create(name.c_str(), appendData, 7, nullptr, 3, 0, nullptr);
    assert(h != invalid && write(h, "cd", 2, &n, nullptr));
    assert(close(h));
    std::string text;
    std::getline(std::ifstream(file), text);
    assert(text == "ab23456789cd");

    const auto wfopen = api<FILE* WINAPI (*)(const char16_t*, const char16_t*)>(stdio, "_wfopen");
    const auto fclose = api<int WINAPI (*)(FILE*)>(stdio, "fclose");
    FILE* f = wfopen(name.c_str(), u"rb");
    assert(f && inherited(file, found) == 0 && found == 1);
    assert(!fclose(f));
}

static void numbers() {
    const auto narrow = api<uint32_t WINAPI (*)(const char*, char**, int)>(convert, "strtoul");
    const auto wide = api<uint32_t WINAPI (*)(const char16_t*, char16_t**, int)>(convert, "wcstoul");
    const struct { const char* text; uint32_t value; int error; long length; } cases[] = {
        {"42", 42, 0, 2}, {"-2", 0xfffffffeu, 0, 2}, {" \t-1x", 0xffffffffu, 0, 4}, {"4294967295", 0xffffffffu, 0, 10},
        {"-4294967295", 1, 0, 11}, {"4294967296", 0xffffffffu, ERANGE, 10}, {"-4294967296", 0xffffffffu, ERANGE, 11},
        {"99999999999999999999999", 0xffffffffu, ERANGE, 23}, {"-99999999999999999999999", 0xffffffffu, ERANGE, 24},
        {"none", 0, 0, 0},
    };
    for (const auto& c : cases) {
        char* end = nullptr;
        errno = 0;
        assert(narrow(c.text, &end, 10) == c.value && errno == c.error && end - c.text == c.length);
        const std::u16string text(c.text, c.text + std::strlen(c.text));
        char16_t* wideEnd = nullptr;
        errno = 0;
        assert(wide(text.c_str(), &wideEnd, 10) == c.value && errno == c.error && wideEnd - text.c_str() == c.length);
    }
    errno = EINTR; // (a conversion that works leaves errno alone)
    assert(narrow("7", nullptr, 10) == 7 && errno == EINTR);
}

static uint32_t WINAPI threadEntry(void* out) {
    *static_cast<uint32_t*>(out) = uint32_t(gettid());
    return 7;
}

static void threads() {
    const auto begin = api<uintptr_t WINAPI (*)(void*, unsigned, uint32_t WINAPI (*)(void*), void*, unsigned, unsigned*)>(runtime, "_beginthreadex");
    const auto id = api<uint32_t WINAPI (*)(void*)>(kernel, "GetThreadId");
    const auto wait = api<uint32_t WINAPI (*)(void*, uint32_t)>(kernel, "WaitForSingleObject");
    const auto close = api<HandleCall>(kernel, "CloseHandle");
    uint32_t own = 0;
    unsigned given = 0;
    void* thread = reinterpret_cast<void*>(begin(nullptr, 0, threadEntry, &own, 0, &given));
    assert(thread && given && id(thread) == given);
    assert(wait(thread, 5000) == 0 && own == given && id(thread) == given); // (a finished one keeps its id)
    assert(close(thread));
    assert(id(thread) == 0 && ffxvk::lastError() == 6);
    assert(id(reinterpret_cast<void*>(intptr_t(-2))) == uint32_t(gettid()));
}

static void environment() {
    const auto narrow = api<uint32_t WINAPI (*)(const char*, char*, uint32_t)>(kernel, "GetEnvironmentVariableA");
    const auto wide = api<uint32_t WINAPI (*)(const char16_t*, char16_t*, uint32_t)>(kernel, "GetEnvironmentVariableW");
    char buffer[8];
    unsetenv("FFXVK_TEST");
    ffxvk::lastError() = 0;
    assert(!narrow("FFXVK_TEST", buffer, 8) && ffxvk::lastError() == 203);
    ffxvk::lastError() = 0;
    assert(!wide(u"FFXVK_TEST", nullptr, 0) && ffxvk::lastError() == 203);
    setenv("FFXVK_TEST", "abc", 1);
    assert(narrow("FFXVK_TEST", buffer, 3) == 4); // (too small: the size it needs)
    assert(narrow("FFXVK_TEST", buffer, 8) == 3 && !std::strcmp(buffer, "abc"));
}

static int runs;
static int WINAPI initialize(void*, void* parameter, void** context) {
    *context = parameter;
    return ++runs > 1;
}

static void once() {
    const auto execute = api<int WINAPI (*)(void*, int WINAPI (*)(void*, void*, void**), void*, void**)>(kernel, "InitOnceExecuteOnce");
    void* block = nullptr;
    void* context = nullptr;
    assert(!execute(&block, initialize, &runs, &context)); // a failed one is tried again, a finished one is not
    assert(execute(&block, initialize, &runs, &context) && execute(&block, initialize, &runs, &context));
    assert(runs == 2 && context == &runs);
}

int main() {
    ffxvk::ensureThread();
    char pattern[] = "/tmp/ffxvk-stand-ins-XXXXXX";
    const std::filesystem::path dir = std::filesystem::canonical(mkdtemp(pattern));
    vulkanByName();
    files(dir);
    numbers();
    threads();
    environment();
    once();
    std::filesystem::remove(dir / "kernels.bin");
    std::filesystem::remove(dir);
}
