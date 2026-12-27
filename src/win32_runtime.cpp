#include "win32_runtime.h"

#include "teb.h"

#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_map>

#define WINAPI __attribute__((ms_abi))

namespace ffxvk {
namespace {

constexpr uint32_t invalidHandle = 6, invalidParameter = 87, notEnoughMemory = 8,
                   notSupported = 50;
constexpr uint32_t infinite = 0xffffffffu, waitFailed = 0xffffffffu, waitTimeout = 258;

struct Handle {
    enum Kind { event, thread, file } kind;
    std::mutex mutex;
    std::condition_variable changed;
    bool signaled = false;
    bool manualReset = false;
    bool started = false;
    uint32_t tid = 0;
    uint32_t exitCode = 0;
    int fd = -1;
    uint32_t access = 0; // (file handles: fileAccess of the access CreateFileW was asked for)
    explicit Handle(Kind k) : kind(k) {}
};

std::mutex handlesMutex;
std::unordered_map<uintptr_t, std::shared_ptr<Handle>> handles;
// Never recycle an ID: a stale caller handle cannot refer to a later object.
uintptr_t nextHandle = 0x10000;

// open files, for CreateFileW's share-mode contract (guarded by openFilesMutex).
// Keyed by the host inode identity, not the path: two names for one file are one file.
struct OpenFileInfo {
    std::string path;
    uint64_t dev = 0, ino = 0;
    uint32_t access = 0;
    uint32_t share = 0;
};
std::mutex openFilesMutex;
std::map<uintptr_t, OpenFileInfo> openFiles;

constexpr uint32_t genericRead = 0x80000000u, genericWrite = 0x40000000u, genericAll = 0x10000000u;
constexpr uint32_t readData = 1, writeData = 2, appendData = 4; // FILE_READ_DATA, FILE_WRITE_DATA, FILE_APPEND_DATA

// What an access mask lets its handle do, as genericRead and genericWrite: the mask can also say it with GENERIC_ALL
// or the file-specific rights (FILE_GENERIC_READ and FILE_GENERIC_WRITE are made of those).
uint32_t fileAccess(uint32_t mask) {
    return (mask & (genericRead | genericAll | readData) ? genericRead : 0) |
           (mask & (genericWrite | genericAll | writeData | appendData) ? genericWrite : 0);
}

// Windows sharing rules: a new open must be allowed by every existing handle's share
// mode, and the new share mode must allow every existing handle's access.
bool shareBlocked(uint32_t existingAccess, uint32_t existingShare, uint32_t newAccess, uint32_t newShare) {
    constexpr uint32_t read = genericRead, write = genericWrite;
    if ((newAccess & read) && !(existingShare & 1u)) return true;    // FILE_SHARE_READ
    if ((newAccess & write) && !(existingShare & 2u)) return true;   // FILE_SHARE_WRITE
    if ((existingAccess & read) && !(newShare & 1u)) return true;
    if ((existingAccess & write) && !(newShare & 2u)) return true;
    return false;
}

// the host errno as the Win32 error a caller checks for
uint32_t errToWin32() {
    switch (errno) {
    case EACCES: case EPERM: return 5;            // ERROR_ACCESS_DENIED
    case EEXIST: return 80;                       // ERROR_FILE_EXISTS
    case ENOMEM: return 8;                        // ERROR_NOT_ENOUGH_MEMORY
    case EMFILE: case ENFILE: return 4;           // ERROR_TOO_MANY_OPEN_FILES
    case ENOENT: case ENOTDIR: case EISDIR: return 2; // ERROR_FILE_NOT_FOUND
    case EINVAL: return 87;                       // ERROR_INVALID_PARAMETER
    default: return 3;                            // ERROR_PATH_NOT_FOUND
    }
}

// INVALID_HANDLE_VALUE: the documented failure sentinel of CreateFileW
void* invalidFileHandle() { return reinterpret_cast<void*>(intptr_t(-1)); }

void* insert(const std::shared_ptr<Handle>& object) {
    std::lock_guard lock(handlesMutex);
    if (nextHandle > std::numeric_limits<uintptr_t>::max() - 4) return nullptr;
    const uintptr_t id = nextHandle;
    nextHandle += 4;
    handles.emplace(id, object);
    return reinterpret_cast<void*>(id);
}

std::shared_ptr<Handle> lookup(void* handle) {
    std::lock_guard lock(handlesMutex);
    const auto found = handles.find(reinterpret_cast<uintptr_t>(handle));
    return found == handles.end() ? nullptr : found->second;
}

WINAPI void* localAlloc(uint32_t flags, size_t size) {
    // LMEM_MOVEABLE requires a separate movable-memory API; these DLLs use fixed blocks.
    if (flags & ~0x40u) return lastError() = notSupported, nullptr;
    void* p = (flags & 0x40) ? std::calloc(1, size ? size : 1) : std::malloc(size ? size : 1);
    if (!p) lastError() = notEnoughMemory;
    return p;
}

WINAPI void* createEvent(void* security, int manualReset, int initialState, const char16_t* name) {
    // Named interprocess objects and inheritable handles have no native-host equivalent.
    if (security || (name && *name)) return lastError() = notSupported, nullptr;
    try {
        auto object = std::make_shared<Handle>(Handle::event);
        object->manualReset = manualReset != 0;
        object->signaled = initialState != 0;
        void* handle = insert(object);
        if (!handle) lastError() = notEnoughMemory;
        else lastError() = 0;
        return handle;
    } catch (const std::bad_alloc&) {
        return lastError() = notEnoughMemory, nullptr;
    }
}

WINAPI int setEvent(void* handle) {
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::event) return lastError() = invalidHandle, 0;
    std::lock_guard lock(object->mutex);
    object->signaled = true;
    if (object->manualReset) object->changed.notify_all();
    else object->changed.notify_one();
    return 1;
}

WINAPI int resetEvent(void* handle) {
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::event) return lastError() = invalidHandle, 0;
    std::lock_guard lock(object->mutex);
    object->signaled = false;
    return 1;
}

WINAPI uint32_t waitForSingleObject(void* handle, uint32_t timeout) {
    const auto object = lookup(handle);
    if (!object) return lastError() = invalidHandle, waitFailed;
    std::unique_lock lock(object->mutex);
    if (timeout == infinite) object->changed.wait(lock, [&] { return object->signaled; });
    else if (!object->changed.wait_for(lock, std::chrono::milliseconds(timeout), [&] { return object->signaled; }))
        return waitTimeout;
    if (object->kind == Handle::event && !object->manualReset) object->signaled = false;
    return 0;
}

WINAPI uint32_t waitForSingleObjectEx(void* handle, uint32_t timeout, int) {
    return waitForSingleObject(handle, timeout);
}
WINAPI int closeHandle(void* handle) {
    std::shared_ptr<Handle> object;
    {
        std::lock_guard lock(handlesMutex);
        const auto found = handles.find(reinterpret_cast<uintptr_t>(handle));
        if (found == handles.end()) return lastError() = invalidHandle, 0;
        object = found->second;
        handles.erase(found);
    }
    if (object->kind == Handle::file) {
        // the handle's lock pins the descriptor against an in-flight read/write: a close
        // cannot free an fd another call has already resolved onto
        std::lock_guard fileLock(object->mutex);
        if (object->fd >= 0) {
            ::close(object->fd);
            object->fd = -1;
        }
        std::lock_guard lock(openFilesMutex);
        openFiles.erase(reinterpret_cast<uintptr_t>(handle));
    }
    // Running threads and existing waiters retain shared ownership of the state.
    return 1;
}

using ThreadEntry = uint32_t WINAPI (*)(void*);
struct ThreadStart {
    std::shared_ptr<Handle> object;
    ThreadEntry entry;
    void* argument;
};

void* startThread(void* raw) {
    std::unique_ptr<ThreadStart> start(static_cast<ThreadStart*>(raw));
    auto object = start->object;
    ensureThread();
    {
        std::lock_guard lock(object->mutex);
        object->tid = uint32_t(syscall(SYS_gettid));
        object->started = true;
        object->changed.notify_all();
    }
    const uint32_t code = start->entry(start->argument);
    {
        std::lock_guard lock(object->mutex);
        object->exitCode = code;
        object->signaled = true;
        object->changed.notify_all();
    }
    return nullptr;
}

WINAPI void* createThread(void* security, size_t stackSize, ThreadEntry entry, void* argument,
                          uint32_t flags, uint32_t* threadId) {
    // CREATE_SUSPENDED cannot be represented by a normally running pthread.
    if (security || flags) return lastError() = notSupported, nullptr;
    if (!entry) return lastError() = invalidParameter, nullptr;
    try {
        auto object = std::make_shared<Handle>(Handle::thread);
        auto start = std::make_unique<ThreadStart>(ThreadStart{object, entry, argument});
        pthread_attr_t attr;
        if (pthread_attr_init(&attr)) return lastError() = notEnoughMemory, nullptr;
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (stackSize) {
            const size_t page = size_t(sysconf(_SC_PAGESIZE));
            const size_t minimum = std::max<size_t>(stackSize, size_t(PTHREAD_STACK_MIN));
            if (minimum > std::numeric_limits<size_t>::max() - page + 1 ||
                pthread_attr_setstacksize(&attr, (minimum + page - 1) / page * page)) {
                pthread_attr_destroy(&attr);
                return lastError() = invalidParameter, nullptr;
            }
        }
        void* handle = insert(object);
        if (!handle) {
            pthread_attr_destroy(&attr);
            return lastError() = notEnoughMemory, nullptr;
        }
        pthread_t native;
        const int error = pthread_create(&native, &attr, startThread, start.get());
        pthread_attr_destroy(&attr);
        if (error) {
            closeHandle(handle);
            return lastError() = notEnoughMemory, nullptr;
        }
        start.release();
        std::unique_lock lock(object->mutex);
        object->changed.wait(lock, [&] { return object->started; });
        if (threadId) *threadId = object->tid;
        return handle;
    } catch (const std::bad_alloc&) {
        return lastError() = notEnoughMemory, nullptr;
    }
}

WINAPI int getExitCodeThread(void* handle, uint32_t* code) {
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::thread) return lastError() = invalidHandle, 0;
    if (!code) return lastError() = invalidParameter, 0;
    std::lock_guard lock(object->mutex);
    *code = object->signaled ? object->exitCode : 259; // STILL_ACTIVE
    return 1;
}

} // namespace

// _beginthreadex: a thread the caller can wait on, close, and read the exit code of —
// so it is registered in the handle table like CreateThread's, not a bare pthread id.
void* beginThreadHandle(void* security, unsigned stackSize, uint32_t (WINAPI *entry)(void*), void* argument,
                        unsigned flags, unsigned* threadId) {
    // CREATE_SUSPENDED cannot be represented by a normally running pthread.
    if (security || !entry || flags) return lastError() = flags & 0x4u ? notSupported : invalidParameter, nullptr;
    try {
        auto object = std::make_shared<Handle>(Handle::thread);
        auto start = std::make_unique<ThreadStart>(ThreadStart{object, entry, argument});
        pthread_attr_t attr;
        if (pthread_attr_init(&attr)) return lastError() = notEnoughMemory, nullptr;
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        if (stackSize) {
            const size_t page = size_t(sysconf(_SC_PAGESIZE));
            const size_t minimum = std::max<size_t>(stackSize, size_t(PTHREAD_STACK_MIN));
            if (minimum > std::numeric_limits<size_t>::max() - page + 1 ||
                pthread_attr_setstacksize(&attr, (minimum + page - 1) / page * page)) {
                pthread_attr_destroy(&attr);
                return lastError() = invalidParameter, nullptr;
            }
        }
        void* handle = insert(object);
        if (!handle) {
            pthread_attr_destroy(&attr);
            return lastError() = notEnoughMemory, nullptr;
        }
        pthread_t native;
        const int error = pthread_create(&native, &attr, startThread, start.get());
        pthread_attr_destroy(&attr);
        if (error) {
            closeHandle(handle);
            return lastError() = notEnoughMemory, nullptr;
        }
        start.release();
        std::unique_lock lock(object->mutex);
        object->changed.wait(lock, [&] { return object->started; });
        if (threadId) *threadId = object->tid;
        return handle;
    } catch (const std::bad_alloc&) {
        return lastError() = notEnoughMemory, nullptr;
    }
}

namespace {

uint32_t currentOrHandleTid(void* handle) {
    if (handle == reinterpret_cast<void*>(intptr_t(-2))) return uint32_t(syscall(SYS_gettid));
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::thread) return 0;
    std::lock_guard lock(object->mutex);
    return object->signaled ? 0 : object->tid;
}

// (a finished thread keeps its id for as long as a handle to it is open)
WINAPI uint32_t getThreadId(void* handle) {
    if (handle == reinterpret_cast<void*>(intptr_t(-2))) return uint32_t(syscall(SYS_gettid)); // GetCurrentThread()
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::thread) return lastError() = invalidHandle, 0;
    std::lock_guard lock(object->mutex);
    return object->tid;
}

WINAPI int setThreadPriority(void* handle, int priority) {
    const uint32_t tid = currentOrHandleTid(handle);
    if (!tid) return lastError() = invalidHandle, 0;
    // Win32 priority classes have no exact Linux equivalent; nice preserves the direction.
    int niceValue;
    if (priority == -15) niceValue = 19; // THREAD_PRIORITY_IDLE
    else if (priority == 15) niceValue = -20; // THREAD_PRIORITY_TIME_CRITICAL
    else if (priority >= -2 && priority <= 2) niceValue = -priority * 5;
    else return lastError() = invalidParameter, 0;
    if (setpriority(PRIO_PROCESS, id_t(tid), niceValue) != 0)
        return lastError() = errno == EPERM || errno == EACCES ? 5 : invalidParameter, 0;
    return 1;
}

WINAPI int32_t setThreadDescription(void* handle, const char16_t* description) {
    const uint32_t tid = currentOrHandleTid(handle);
    if (!tid || !description) return int32_t(0x80070057u); // E_INVALIDARG
    std::string name;
    for (size_t i = 0; description[i]; ++i) {
        uint32_t c = description[i];
        if (c >= 0xd800 && c <= 0xdbff && description[i + 1] >= 0xdc00 && description[i + 1] <= 0xdfff)
            c = 0x10000 + ((c - 0xd800) << 10) + description[++i] - 0xdc00;
        std::string piece;
        if (c < 0x80) piece += char(c);
        else if (c < 0x800) piece += char(0xc0 | c >> 6), piece += char(0x80 | (c & 63));
        else if (c < 0x10000) piece += char(0xe0 | c >> 12), piece += char(0x80 | ((c >> 6) & 63)), piece += char(0x80 | (c & 63));
        else piece += char(0xf0 | c >> 18), piece += char(0x80 | ((c >> 12) & 63)), piece += char(0x80 | ((c >> 6) & 63)), piece += char(0x80 | (c & 63));
        if (name.size() + piece.size() > 15) break;
        name += piece;
    }
    FILE* file = std::fopen(("/proc/self/task/" + std::to_string(tid) + "/comm").c_str(), "w");
    if (!file) return int32_t(0x80070000u | uint32_t(errno));
    const bool wrote = std::fwrite(name.data(), 1, name.size(), file) == name.size();
    const bool closed = std::fclose(file) == 0;
    return wrote && closed ? 0 : int32_t(0x80004005u);
}

struct CriticalSection { std::recursive_mutex mutex; };
CriticalSection* criticalSection(void* storage) {
    CriticalSection* pointer;
    std::memcpy(&pointer, storage, sizeof pointer);
    return pointer;
}
WINAPI void initializeCriticalSection(void* storage) {
    auto* object = new CriticalSection;
    std::memset(storage, 0, 40); // sizeof(CRITICAL_SECTION), x86-64 Windows
    std::memcpy(storage, &object, sizeof object);
    const int32_t unlocked = -1;
    std::memcpy(static_cast<char*>(storage) + 8, &unlocked, sizeof unlocked);
}
WINAPI int tryEnterCriticalSection(void* storage) { return criticalSection(storage)->mutex.try_lock() ? 1 : 0; }
WINAPI void enterCriticalSection(void* storage) { criticalSection(storage)->mutex.lock(); }
WINAPI void leaveCriticalSection(void* storage) { criticalSection(storage)->mutex.unlock(); }
WINAPI void deleteCriticalSection(void* storage) {
    delete criticalSection(storage);
    std::memset(storage, 0, 40);
}
WINAPI void sleep(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

} // namespace

// ---- file services: the DLLs read resources from their own image file
namespace {

// UTF-16 to UTF-8 (self-contained: this file also builds standalone in the runtime checks)
std::string utf16ToUtf8(const char16_t* s) {
    std::string out;
    for (int i = 0; s && s[i]; ++i) {
        uint32_t c = s[i];
        if (c >= 0xd800 && c < 0xdc00 && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000)
            c = 0x10000 + ((c - 0xd800) << 10) + (s[++i] - 0xdc00);
        if (c < 0x80) out += char(c);
        else if (c < 0x800) out += char(0xc0 | c >> 6), out += char(0x80 | (c & 0x3f));
        else if (c < 0x10000) out += char(0xe0 | c >> 12), out += char(0x80 | ((c >> 6) & 0x3f)), out += char(0x80 | (c & 0x3f));
        else out += char(0xf0 | c >> 18), out += char(0x80 | ((c >> 12) & 0x3f)), out += char(0x80 | ((c >> 6) & 0x3f)), out += char(0x80 | (c & 0x3f));
    }
    return out;
}

std::string narrowPath(const char16_t* name) {
    if (!name) return {};
    std::string path = utf16ToUtf8(name); // UTF-8, not ASCII-only: the DLL may live in a non-ASCII path
    for (char& c : path)
        if (c == '\\') c = '/';
    if (path.size() > 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') path.erase(0, 2); // ("Z:"/"C:" → root)
    return path;
}

WINAPI void* createFileW(const char16_t* name, uint32_t desired, uint32_t share, void* security, uint32_t creation,
                         uint32_t, void*) {
    if (security) return lastError() = notSupported, invalidFileHandle();
    const std::string path = narrowPath(name);
    if (path.empty()) return lastError() = invalidParameter, invalidFileHandle();
    if (creation < 1 || creation > 5) return lastError() = invalidParameter, invalidFileHandle();
    const uint32_t access = fileAccess(desired);
    // TRUNCATE_EXISTING needs write access, as on Windows
    if (creation == 5 && !(access & genericWrite)) return lastError() = invalidParameter, invalidFileHandle();
    int base = O_CLOEXEC | ((access & genericWrite) ? ((access & genericRead) ? O_RDWR : O_WRONLY) : O_RDONLY);
    if ((desired & appendData) && !(desired & (genericWrite | genericAll | writeData))) base |= O_APPEND; // (append-only access)
    int fd = -1;
    bool existed = false;
    // (the share check and the registration happen under one lock hold below, so two
    // racing opens cannot both be admitted; the inode identity comes from fstat, so two
    // names for one file are treated as one file. Nothing is emptied until the open is
    // allowed: a refused one must leave the file as it was)
    std::lock_guard<std::mutex> registryLock(openFilesMutex);
    if (creation == 1) fd = ::open(path.c_str(), base | O_CREAT | O_EXCL, 0644); // CREATE_NEW: exclusive, or the error is ERROR_FILE_EXISTS
    else if (creation == 2 || creation == 4) { // CREATE_ALWAYS / OPEN_ALWAYS: the exclusive try tells created from existing
        fd = ::open(path.c_str(), base | O_CREAT | O_EXCL, 0644);
        if (fd < 0 && errno == EEXIST) {
            existed = true;
            fd = ::open(path.c_str(), base);
        }
    } else fd = ::open(path.c_str(), base); // OPEN_EXISTING, TRUNCATE_EXISTING
    if (fd < 0) return lastError() = errToWin32(), invalidFileHandle();
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        const uint32_t err = errToWin32();
        ::close(fd);
        return lastError() = err, invalidFileHandle();
    }
    const uint64_t dev = uint64_t(st.st_dev), ino = uint64_t(st.st_ino);
    for (const auto& entry : openFiles)
        if (entry.second.dev == dev && entry.second.ino == ino && shareBlocked(entry.second.access, entry.second.share, access, share)) {
            ::close(fd);
            return lastError() = 32, invalidFileHandle(); // ERROR_SHARING_VIOLATION
        }
    try {
        auto object = std::make_shared<Handle>(Handle::file);
        object->fd = fd;
        object->access = access;
        const bool empties = creation == 5 || (creation == 2 && existed);
        // (CREATE_ALWAYS empties the file for a read-only handle too, which ftruncate refuses)
        if (empties && S_ISREG(st.st_mode) && ((access & genericWrite) ? ::ftruncate(fd, 0) : ::truncate(path.c_str(), 0)) != 0) {
            const uint32_t err = errToWin32();
            ::close(fd);
            return lastError() = err, invalidFileHandle();
        }
        void* handle = insert(object);
        if (!handle) {
            ::close(fd);
            return lastError() = notEnoughMemory, invalidFileHandle();
        }
        openFiles[reinterpret_cast<uintptr_t>(handle)] = OpenFileInfo{path, dev, ino, access, share};
        // CREATE_ALWAYS / OPEN_ALWAYS report an existing file through the error, not failure
        lastError() = existed ? 183 : 0; // ERROR_ALREADY_EXISTS
        return handle;
    } catch (const std::bad_alloc&) {
        ::close(fd);
        return lastError() = notEnoughMemory, invalidFileHandle();
    }
}

WINAPI int readFile(void* handle, void* buffer, uint32_t bytes, uint32_t* read, void* overlapped) {
    if (read) *read = 0; // (the byte count clears before any failure exit)
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::file) return lastError() = invalidHandle, 0;
    if (!(object->access & genericRead)) return lastError() = 5, 0; // ERROR_ACCESS_DENIED
    std::lock_guard fileLock(object->mutex); // the descriptor stays pinned for the whole operation
    if (object->fd < 0) return lastError() = invalidHandle, 0;
    ssize_t n;
    if (overlapped) {
        const uint32_t* fields = static_cast<const uint32_t*>(overlapped); // Offset (16), OffsetHigh (20)
        const uint64_t at = uint64_t(fields[4]) | (uint64_t(fields[5]) << 32);
        n = at == uint64_t(-1) ? ::read(object->fd, buffer, bytes) // FILE_USE_FILE_POINTER_POSITION
                               : ::pread(object->fd, buffer, bytes, off_t(at));
    } else n = ::read(object->fd, buffer, bytes);
    if (n < 0) return lastError() = errToWin32(), 0;
    if (read) *read = uint32_t(n);
    return 1;
}

WINAPI int writeFile(void* handle, const void* buffer, uint32_t bytes, uint32_t* written, void* overlapped) {
    if (written) *written = 0;
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::file) return lastError() = invalidHandle, 0;
    if (!(object->access & genericWrite)) return lastError() = 5, 0; // ERROR_ACCESS_DENIED
    std::lock_guard fileLock(object->mutex);
    if (object->fd < 0) return lastError() = invalidHandle, 0;
    ssize_t n;
    if (overlapped) {
        const uint32_t* fields = static_cast<const uint32_t*>(overlapped);
        const uint64_t at = uint64_t(fields[4]) | (uint64_t(fields[5]) << 32);
        n = at == uint64_t(-1) ? ::write(object->fd, buffer, bytes) : ::pwrite(object->fd, buffer, bytes, off_t(at));
    } else n = ::write(object->fd, buffer, bytes);
    if (n < 0) return lastError() = errToWin32(), 0;
    if (written) *written = uint32_t(n);
    return 1;
}

WINAPI int getFileSizeEx(void* handle, int64_t* size) {
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::file) return lastError() = invalidHandle, 0;
    std::lock_guard fileLock(object->mutex); // the descriptor stays pinned against a concurrent close
    if (object->fd < 0) return lastError() = invalidHandle, 0;
    struct stat st;
    if (::fstat(object->fd, &st) != 0) return lastError() = errToWin32(), 0;
    if (size) *size = static_cast<int64_t>(st.st_size);
    return 1;
}

WINAPI int setFilePointerEx(void* handle, int64_t distance, int64_t* newPosition, uint32_t method) {
    const auto object = lookup(handle);
    if (!object || object->kind != Handle::file) return lastError() = invalidHandle, 0;
    std::lock_guard fileLock(object->mutex);
    if (object->fd < 0) return lastError() = invalidHandle, 0;
    if (method > 2) return lastError() = invalidParameter, 0;
    const int whence = method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : SEEK_END;
    const off_t r = ::lseek(object->fd, static_cast<off_t>(distance), whence);
    if (r < 0) return lastError() = errToWin32(), 0;
    if (newPosition) *newPosition = static_cast<int64_t>(r);
    return 1;
}


} // namespace

void* runtimeStandIn(const std::string& dll, const std::string& name) {
    if (dll != "kernel32.dll") return nullptr;
#define ENTRY(text, function) if (name == text) return reinterpret_cast<void*>(&function)
    ENTRY("LocalAlloc", localAlloc);
    ENTRY("CreateEventW", createEvent);
    ENTRY("SetEvent", setEvent);
    ENTRY("ResetEvent", resetEvent);
    ENTRY("WaitForSingleObject", waitForSingleObject);
    ENTRY("WaitForSingleObjectEx", waitForSingleObjectEx);
    ENTRY("TryEnterCriticalSection", tryEnterCriticalSection);
    ENTRY("CloseHandle", closeHandle);
    ENTRY("CreateFileW", createFileW);
    ENTRY("ReadFile", readFile);
    ENTRY("WriteFile", writeFile);
    ENTRY("GetFileSizeEx", getFileSizeEx);
    ENTRY("SetFilePointerEx", setFilePointerEx);
    ENTRY("CreateThread", createThread);
    ENTRY("GetExitCodeThread", getExitCodeThread);
    ENTRY("GetThreadId", getThreadId);
    ENTRY("SetThreadPriority", setThreadPriority);
    ENTRY("SetThreadDescription", setThreadDescription);
    ENTRY("InitializeCriticalSection", initializeCriticalSection);
    ENTRY("EnterCriticalSection", enterCriticalSection);
    ENTRY("LeaveCriticalSection", leaveCriticalSection);
    ENTRY("DeleteCriticalSection", deleteCriticalSection);
    ENTRY("Sleep", sleep);
#undef ENTRY
    return nullptr;
}


// DeleteFileW's share contract: a delete fails while any open of the same file lacks
// FILE_SHARE_DELETE (identified by inode, so path aliasing cannot slip past it).
bool shareDeleteBlocks(const std::string& path, uint64_t* outDev, uint64_t* outIno) {
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return false;
    const uint64_t dev = uint64_t(st.st_dev), ino = uint64_t(st.st_ino);
    if (outDev) *outDev = dev;
    if (outIno) *outIno = ino;
    std::lock_guard lock(openFilesMutex);
    for (const auto& entry : openFiles)
        if (entry.second.dev == dev && entry.second.ino == ino && !(entry.second.share & 4u)) return true;
    return false;
}
void fileDeleted(uint64_t dev, uint64_t ino) { // (the name is gone; existing handles keep the unlinked inode, POSIX-wise)
    std::lock_guard lock(openFilesMutex);
    for (auto it = openFiles.begin(); it != openFiles.end();)
        it = it->second.dev == dev && it->second.ino == ino ? openFiles.erase(it) : std::next(it);
}

} // namespace ffxvk
