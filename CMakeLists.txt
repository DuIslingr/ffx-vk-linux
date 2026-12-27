cmake_minimum_required(VERSION 3.20)
project(ffx-vk-linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    message(FATAL_ERROR "ffx-vk-linux loads x86-64 Windows DLLs: Linux on x86-64 only")
endif()

find_package(Vulkan REQUIRED)

# FFXVK_PORTABLE: binaries that load on glibc 2.31 and later, whatever glibc and libstdc++ built them
# (src/glibc_compat.cpp, tools/check_portability.py)
include(CheckCXXSourceCompiles)
check_cxx_source_compiles("#include <features.h>\n#ifndef __GLIBC__\n#error\n#endif\nint main() {}" FFXVK_HAVE_GLIBC)
option(FFXVK_PORTABLE "Link libstdc++ statically and ask only for glibc 2.31's symbol versions" ${FFXVK_HAVE_GLIBC})
set(FFXVK_GLIBC_WRAPS __isoc23_strtol __isoc23_strtoul __isoc23_strtoll __isoc23_strtoull __isoc23_sscanf sqrtf stat lstat fstat dlopen dlsym dlclose
    pthread_create pthread_once pthread_key_create pthread_key_delete pthread_getspecific pthread_setspecific
    pthread_attr_getstack pthread_attr_setstacksize pthread_getattr_np pthread_cond_clockwait pthread_mutex_trylock
    arc4random __libc_single_threaded)
if(FFXVK_PORTABLE)
    add_library(ffxvk_glibc_compat OBJECT src/glibc_compat.cpp)
    set_target_properties(ffxvk_glibc_compat PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(ffxvk_glibc_compat_start OBJECT src/glibc_compat_start.cpp)   # (executables)
    set_target_properties(ffxvk_glibc_compat_start PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()
function(ffxvk_portable target)
    if(NOT FFXVK_PORTABLE)
        return()
    endif()
    target_sources(${target} PRIVATE $<TARGET_OBJECTS:ffxvk_glibc_compat>)
    foreach(symbol ${FFXVK_GLIBC_WRAPS})
        target_link_options(${target} PRIVATE LINKER:--wrap=${symbol})
    endforeach()
    # libstdc++ inside (the newest GLIBCXX the compiler's headers ask for is not on older systems);
    # libdl and libpthread needed, where glibc before 2.34 keeps the dl and pthread functions
    target_link_options(${target} PRIVATE -static-libstdc++ LINKER:--push-state,--no-as-needed -l:libdl.so.2 -l:libpthread.so.0 LINKER:--pop-state)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "EXECUTABLE")
        target_sources(${target} PRIVATE $<TARGET_OBJECTS:ffxvk_glibc_compat_start>)
        target_link_options(${target} PRIVATE LINKER:--wrap=__libc_start_main)
    endif()
endfunction()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
# OpenSSL: headers only (1.1.1, 3.x or 4.x); libcrypto is loaded at run time by soname (src/libcrypto.cpp)
find_package(OpenSSL REQUIRED)
get_target_property(OPENSSL_HEADERS OpenSSL::Crypto INTERFACE_INCLUDE_DIRECTORIES)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DRM REQUIRED libdrm libdrm_amdgpu)   # (headers: both are loaded at run time, src/adapter.cpp)

# SPIRV-Tools (its parser, for the SPIR-V rewrite), linked statically: from the submodules
# third_party/SPIRV-Tools and SPIRV-Headers, else a system libSPIRV-Tools.a, else (with a warning)
# the shared library, whose unversioned soname only development packages install.
set(FFXVK_SPIRV_TOOLS_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SPIRV-Tools CACHE PATH "SPIRV-Tools source tree")
set(FFXVK_SPIRV_HEADERS_SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SPIRV-Headers CACHE PATH "SPIRV-Headers source tree")
if(EXISTS ${FFXVK_SPIRV_TOOLS_SOURCE}/CMakeLists.txt AND EXISTS ${FFXVK_SPIRV_HEADERS_SOURCE}/include/spirv)
    set(SPIRV-Headers_SOURCE_DIR ${FFXVK_SPIRV_HEADERS_SOURCE})
    set(SPIRV_SKIP_EXECUTABLES ON)
    set(SPIRV_SKIP_TESTS ON)
    set(SPIRV_WERROR OFF)
    set(SPIRV_TOOLS_BUILD_STATIC ON)
    set(SKIP_SPIRV_TOOLS_INSTALL ON)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    set(CMAKE_CXX_VISIBILITY_PRESET hidden)
    set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
    add_subdirectory(${FFXVK_SPIRV_TOOLS_SOURCE} ${CMAKE_CURRENT_BINARY_DIR}/SPIRV-Tools EXCLUDE_FROM_ALL SYSTEM)
    unset(CMAKE_CXX_VISIBILITY_PRESET)
    unset(CMAKE_VISIBILITY_INLINES_HIDDEN)
    set(SPIRV_TOOLS_LIBRARY SPIRV-Tools-static)
    set(SPIRV_HEADERS_INCLUDE ${FFXVK_SPIRV_HEADERS_SOURCE}/include)
    message(STATUS "SPIRV-Tools: static, from ${FFXVK_SPIRV_TOOLS_SOURCE}")
else()
    find_library(SPIRV_TOOLS_LIBRARY NAMES libSPIRV-Tools.a SPIRV-Tools REQUIRED)
    if(NOT SPIRV_TOOLS_LIBRARY MATCHES "\\.a$")
        message(WARNING "SPIRV-Tools: no source tree (git submodule update --init) and no libSPIRV-Tools.a: the library "
                        "will need ${SPIRV_TOOLS_LIBRARY} at run time, which most systems do not have")
    endif()
    set(SPIRV_HEADERS_INCLUDE "")
endif()

# vk.xml: the Vulkan SDK's or the system's registry
find_file(VK_XML vk.xml PATHS ${Vulkan_INCLUDE_DIR}/../share/vulkan/registry /usr/share/vulkan/registry NO_DEFAULT_PATH)
if(NOT VK_XML)
    message(FATAL_ERROR "vk.xml (the Vulkan registry) not found - install the Vulkan headers' registry")
endif()
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/vk_thunks.inc
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_vk_thunks.py ${VK_XML} ${CMAKE_CURRENT_BINARY_DIR}/vk_thunks.inc
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_vk_thunks.py ${VK_XML}
    COMMENT "Vulkan thunks from vk.xml")

add_library(ffx_vk_linux SHARED
    src/pe.cpp src/teb.cpp src/win32.cpp src/win32_runtime.cpp src/win32_security.cpp src/libcrypto.cpp
    src/adapter.cpp src/spirv_images.cpp src/vk_thunks.cpp src/ffxvk.cpp
    ${CMAKE_CURRENT_BINARY_DIR}/vk_thunks.inc)
target_include_directories(ffx_vk_linux PUBLIC include third_party/ffx/api/include third_party/ffx/upscalers/include PRIVATE src ${CMAKE_CURRENT_BINARY_DIR} ${SPIRV_HEADERS_INCLUDE} ${OPENSSL_HEADERS} ${DRM_INCLUDE_DIRS})
target_link_libraries(ffx_vk_linux PUBLIC Vulkan::Headers PRIVATE ${CMAKE_DL_LIBS} pthread ${SPIRV_TOOLS_LIBRARY})
# every symbol resolved at link time: a call to libcrypto that bypasses src/libcrypto.cpp fails here
target_link_options(ffx_vk_linux PRIVATE -Wl,--no-undefined)
# only the API exported: nothing of the static libraries inside (SPIRV-Tools, libstdc++) can collide with the host program's
target_link_options(ffx_vk_linux PRIVATE LINKER:--exclude-libs,ALL LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map)
set_target_properties(ffx_vk_linux PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/exports.map)
ffxvk_portable(ffx_vk_linux)
set_target_properties(ffx_vk_linux PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_compile_options(ffx_vk_linux PRIVATE -Wall -Wno-attributes -Wno-deprecated-declarations)

add_executable(peinfo tools/peinfo.cpp)
add_executable(ffxquery tools/ffxquery.cpp tools/upscale_smoke.cpp)
target_link_libraries(ffxquery PRIVATE ffx_vk_linux Vulkan::Vulkan)
ffxvk_portable(ffxquery)

# ffxasync: FSR on a compute-only queue against the graphics queue (needs glslc for its load shader)
find_program(GLSLC glslc)
if(GLSLC)
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_load.inc
        COMMAND ${GLSLC} --target-env=vulkan1.2 -O -mfmt=num -o ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_load.inc ${CMAKE_CURRENT_SOURCE_DIR}/tools/ffxasync_load.comp
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/ffxasync_load.comp
        COMMENT "ffxasync's load shader")
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_raster.inc
        COMMAND ${GLSLC} --target-env=vulkan1.2 -O -mfmt=num -o ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_raster.inc ${CMAKE_CURRENT_SOURCE_DIR}/tools/ffxasync_raster.vert
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tools/ffxasync_raster.vert
        COMMENT "ffxasync's raster load shader")
    add_executable(ffxasync tools/ffxasync.cpp ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_load.inc ${CMAKE_CURRENT_BINARY_DIR}/ffxasync_raster.inc)
    target_include_directories(ffxasync PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
    target_link_libraries(ffxasync PRIVATE ffx_vk_linux Vulkan::Vulkan)
    ffxvk_portable(ffxasync)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(runtime_checks tests/win32_runtime.cpp src/win32_runtime.cpp src/teb.cpp)
    target_include_directories(runtime_checks PRIVATE src)
    target_link_libraries(runtime_checks PRIVATE pthread)
    target_compile_options(runtime_checks PRIVATE -UNDEBUG)
    add_test(NAME windows_runtime COMMAND runtime_checks)
    if(FFXVK_PORTABLE)
        add_test(NAME portable_binaries COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_portability.py
            $<TARGET_FILE:ffx_vk_linux> $<TARGET_FILE:ffxquery>)
    endif()

    # the stand-ins as a DLL finds them, all of the library's code linked in (its own symbols are hidden)
    add_executable(stand_in_checks tests/win32_stand_ins.cpp $<TARGET_OBJECTS:ffx_vk_linux>)
    target_include_directories(stand_in_checks PRIVATE src)
    target_link_libraries(stand_in_checks PRIVATE $<TARGET_PROPERTY:ffx_vk_linux,LINK_LIBRARIES>)
    target_compile_options(stand_in_checks PRIVATE -UNDEBUG)
    add_test(NAME windows_stand_ins COMMAND stand_in_checks)

    add_executable(security_checks tests/win32_security.cpp src/win32_security.cpp src/libcrypto.cpp)
    target_include_directories(security_checks PRIVATE src ${OPENSSL_HEADERS})
    target_link_libraries(security_checks PRIVATE ${CMAKE_DL_LIBS})
    ffxvk_portable(security_checks)
    add_test(NAME windows_security COMMAND security_checks)

    add_executable(spirv_rewrite_checks tests/spirv_rewrite.cpp src/spirv_images.cpp)
    target_include_directories(spirv_rewrite_checks PRIVATE src ${SPIRV_HEADERS_INCLUDE})
    target_link_libraries(spirv_rewrite_checks PRIVATE ${SPIRV_TOOLS_LIBRARY})
    find_program(SPIRV_AS spirv-as)
    find_program(SPIRV_VAL spirv-val)
    if(SPIRV_AS AND SPIRV_VAL)
        add_test(NAME spirv_images COMMAND Python3::Interpreter
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_spirv_images.py $<TARGET_FILE:spirv_rewrite_checks>)
    endif()
endif()
