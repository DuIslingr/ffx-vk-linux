// MIT: glibc 2.31 compatibility for a library built against a newer glibc.
//
// A program built against glibc N asks for the newest version of each glibc function it uses, so
// it does not load on an older glibc even where the function has existed for decades: since 2.34
// the pthread and dl functions carry 2.34 (they moved from libpthread and libdl into libc),
// stat 2.33, C23's strtol 2.38, sqrtf 2.43. The linker redirects those calls here (--wrap, see
// FFXVK_GLIBC_WRAPS in CMakeLists.txt), and each wrapper calls the version glibc 2.31 has, which
// newer glibcs keep under its old name: the same function. libdl.so.2 and libpthread.so.0 are
// needed libraries too, because before 2.34 those versions live there.
// tools/check_portability.py verifies the result.

#include <sys/random.h>
#include <sys/stat.h>
#include <pthread.h>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <ctime>

#define FFXVK_OLD(local, symbol) __asm__(".symver " #local "," #symbol)
#define FFXVK_WRAP extern "C" __attribute__((visibility("hidden")))

extern "C" {
long old_strtol(const char*, char**, int);
unsigned long old_strtoul(const char*, char**, int);
long long old_strtoll(const char*, char**, int);
unsigned long long old_strtoull(const char*, char**, int);
int old_vsscanf(const char*, const char*, va_list);
float old_sqrtf(float);
int old_xstat(int, const char*, struct stat*);
int old_lxstat(int, const char*, struct stat*);
int old_fxstat(int, int, struct stat*);
void* old_dlopen(const char*, int);
void* old_dlsym(void*, const char*);
int old_dlclose(void*);
int old_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int old_pthread_once(pthread_once_t*, void (*)());
int old_pthread_key_create(pthread_key_t*, void (*)(void*));
int old_pthread_key_delete(pthread_key_t);
void* old_pthread_getspecific(pthread_key_t);
int old_pthread_setspecific(pthread_key_t, const void*);
int old_pthread_attr_getstack(const pthread_attr_t*, void**, size_t*);
int old_pthread_attr_setstacksize(pthread_attr_t*, size_t);
int old_pthread_getattr_np(pthread_t, pthread_attr_t*);
int old_pthread_cond_clockwait(pthread_cond_t*, pthread_mutex_t*, clockid_t, const struct timespec*);
int old_pthread_mutex_trylock(pthread_mutex_t*);
}
FFXVK_OLD(old_strtol, strtol@GLIBC_2.2.5);
FFXVK_OLD(old_strtoul, strtoul@GLIBC_2.2.5);
FFXVK_OLD(old_strtoll, strtoll@GLIBC_2.2.5);
FFXVK_OLD(old_strtoull, strtoull@GLIBC_2.2.5);
FFXVK_OLD(old_vsscanf, __isoc99_vsscanf@GLIBC_2.7);
FFXVK_OLD(old_sqrtf, sqrtf@GLIBC_2.2.5);
FFXVK_OLD(old_xstat, __xstat@GLIBC_2.2.5);
FFXVK_OLD(old_lxstat, __lxstat@GLIBC_2.2.5);
FFXVK_OLD(old_fxstat, __fxstat@GLIBC_2.2.5);
FFXVK_OLD(old_dlopen, dlopen@GLIBC_2.2.5);
FFXVK_OLD(old_dlsym, dlsym@GLIBC_2.2.5);
FFXVK_OLD(old_dlclose, dlclose@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_create, pthread_create@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_once, pthread_once@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_key_create, pthread_key_create@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_key_delete, pthread_key_delete@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_getspecific, pthread_getspecific@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_setspecific, pthread_setspecific@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_attr_getstack, pthread_attr_getstack@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_attr_setstacksize, pthread_attr_setstacksize@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_getattr_np, pthread_getattr_np@GLIBC_2.2.5);
FFXVK_OLD(old_pthread_cond_clockwait, pthread_cond_clockwait@GLIBC_2.30);
FFXVK_OLD(old_pthread_mutex_trylock, pthread_mutex_trylock@GLIBC_2.2.5);

// C23's strtol only adds "0b" prefixes for bases 0 and 2; the callers here (atoi, std::stoul,
// libstdc++'s GLIBCXX_TUNABLES parser) read plain decimal numbers, or are Windows' own strtol family, which has none.
FFXVK_WRAP long __wrap___isoc23_strtol(const char* s, char** end, int base) { return old_strtol(s, end, base); }
FFXVK_WRAP unsigned long __wrap___isoc23_strtoul(const char* s, char** end, int base) { return old_strtoul(s, end, base); }
FFXVK_WRAP long long __wrap___isoc23_strtoll(const char* s, char** end, int base) { return old_strtoll(s, end, base); }
FFXVK_WRAP unsigned long long __wrap___isoc23_strtoull(const char* s, char** end, int base) { return old_strtoull(s, end, base); }
// (C23's sscanf only adds %b and "0b" for %i, which nothing here reads)
FFXVK_WRAP int __wrap___isoc23_sscanf(const char* s, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int n = old_vsscanf(s, format, arguments);
    va_end(arguments);
    return n;
}
FFXVK_WRAP float __wrap_sqrtf(float x) { return old_sqrtf(x); }
// (_STAT_VER on x86-64: the kernel's struct stat, which is glibc's)
FFXVK_WRAP int __wrap_stat(const char* path, struct stat* st) { return old_xstat(1, path, st); }
FFXVK_WRAP int __wrap_lstat(const char* path, struct stat* st) { return old_lxstat(1, path, st); }
FFXVK_WRAP int __wrap_fstat(int fd, struct stat* st) { return old_fxstat(1, fd, st); }
FFXVK_WRAP void* __wrap_dlopen(const char* file, int mode) { return old_dlopen(file, mode); }
FFXVK_WRAP void* __wrap_dlsym(void* handle, const char* name) { return old_dlsym(handle, name); }
FFXVK_WRAP int __wrap_dlclose(void* handle) { return old_dlclose(handle); }
FFXVK_WRAP int __wrap_pthread_create(pthread_t* t, const pthread_attr_t* a, void* (*f)(void*), void* p) { return old_pthread_create(t, a, f, p); }
FFXVK_WRAP int __wrap_pthread_once(pthread_once_t* once, void (*f)()) { return old_pthread_once(once, f); }
FFXVK_WRAP int __wrap_pthread_key_create(pthread_key_t* key, void (*f)(void*)) { return old_pthread_key_create(key, f); }
FFXVK_WRAP int __wrap_pthread_key_delete(pthread_key_t key) { return old_pthread_key_delete(key); }
FFXVK_WRAP void* __wrap_pthread_getspecific(pthread_key_t key) { return old_pthread_getspecific(key); }
FFXVK_WRAP int __wrap_pthread_setspecific(pthread_key_t key, const void* value) { return old_pthread_setspecific(key, value); }
FFXVK_WRAP int __wrap_pthread_attr_getstack(const pthread_attr_t* a, void** stack, size_t* size) { return old_pthread_attr_getstack(a, stack, size); }
FFXVK_WRAP int __wrap_pthread_attr_setstacksize(pthread_attr_t* a, size_t size) { return old_pthread_attr_setstacksize(a, size); }
FFXVK_WRAP int __wrap_pthread_getattr_np(pthread_t t, pthread_attr_t* a) { return old_pthread_getattr_np(t, a); }
FFXVK_WRAP int __wrap_pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t clock, const struct timespec* t) {
    return old_pthread_cond_clockwait(c, m, clock, t);
}
FFXVK_WRAP int __wrap_pthread_mutex_trylock(pthread_mutex_t* m) { return old_pthread_mutex_trylock(m); }
// glibc 2.36's arc4random, for libstdc++'s std::random_device: the kernel's random bytes (getrandom, 2.25)
FFXVK_WRAP uint32_t __wrap_arc4random() {
    uint32_t value = 0;
    for (size_t got = 0; got < sizeof value;) {
        const ssize_t n = getrandom(reinterpret_cast<char*>(&value) + got, sizeof value - got, 0);
        if (n > 0) got += size_t(n);
        else if (errno != EINTR) std::abort();   // (as glibc's arc4random, which cannot fail)
    }
    return value;
}
// glibc 2.32's flag that lets libstdc++ skip atomic reference counts while a process has one
// thread. Never set here: the counts stay atomic, which is always correct.
extern "C" {
__attribute__((visibility("hidden"))) char __wrap___libc_single_threaded = 0;
}
