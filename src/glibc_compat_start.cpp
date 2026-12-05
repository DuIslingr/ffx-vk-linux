// MIT: glibc 2.31 compatibility for the executables (the tools and tests), beside glibc_compat.cpp.
//
// Since glibc 2.34 a program's start code calls __libc_start_main@GLIBC_2.34 without an init function,
// and that glibc runs the program's constructors itself. Older glibcs have only the 2.2.5 version,
// which runs only the init function it is given, so it is given one doing what glibc's own did
// (__libc_csu_init: _init, then the init array). Newer glibcs run a given init function in place of
// their own, so constructors run once either way.

#include <cstdarg>

#define FFXVK_OLD(local, symbol) __asm__(".symver " #local "," #symbol)
#define FFXVK_WRAP extern "C" __attribute__((visibility("hidden")))

using Main = int (*)(int, char**, char**);
using Init = void (*)(int, char**, char**);
extern "C" {
int old_libc_start_main(Main, int, char**, Init, void (*)(), void (*)(), void*);
int old_vsscanf(const char*, const char*, va_list);
void _init();
extern Init __init_array_start[] __attribute__((visibility("hidden")));
extern Init __init_array_end[] __attribute__((visibility("hidden")));
}
FFXVK_OLD(old_libc_start_main, __libc_start_main@GLIBC_2.2.5);
FFXVK_OLD(old_vsscanf, __isoc99_vsscanf@GLIBC_2.7);

static void runConstructors(int argc, char** argv, char** environment) {
    _init();
    for (Init* f = __init_array_start; f != __init_array_end; ++f) (*f)(argc, argv, environment);
}
FFXVK_WRAP int __wrap___libc_start_main(Main main, int argc, char** argv, Init init, void (*fini)(), void (*rtldFini)(), void* stackEnd) {
    return old_libc_start_main(main, argc, argv, init ? init : runConstructors, fini, rtldFini, stackEnd);
}
// (C23's sscanf only adds %b and "0b" for %i, which no tool reads)
FFXVK_WRAP int __wrap___isoc23_sscanf(const char* s, const char* format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int n = old_vsscanf(s, format, arguments);
    va_end(arguments);
    return n;
}
