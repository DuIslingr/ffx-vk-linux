// Additional Windows synchronization and thread services for the native PE host.
#pragma once

#include <cstdint>
#include <string>

namespace ffxvk {

// Returns a Microsoft x64 ABI entry point, or nullptr for an unknown import.
void* runtimeStandIn(const std::string& dll, const std::string& name);

// A registered thread handle for _beginthreadex: waitable, closeable, exit-code readable
// (nullptr on failure). The entry point is the Microsoft x64 ABI, like every Windows
// function here.
void* beginThreadHandle(void* security, unsigned stackSize,
                        uint32_t (__attribute__((ms_abi)) *entry)(void*), void* argument,
                        unsigned flags, unsigned* threadId);

} // namespace ffxvk
