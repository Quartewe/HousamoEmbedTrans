#pragma once
#include "runtime/runtime_snapshot.hpp"
namespace het::runtime {
// Only supports the evidenced IL2CPP invocation and non-interface virtual
// dispatch paths. Unknown control/data flow is an initialization error.
bool ResolveSaveVtableOffsets(const LoadedImage& image, uintptr_t get_virtual_method,
                             uintptr_t get_object_class, const void* method, void* declaring_class,
                             uintptr_t entry, uint32_t& pointer_offset, uint32_t& info_offset,
                             std::string& error);
bool ReadMetadata(uintptr_t address, void* out, size_t length, std::string& error);
} // namespace het::runtime
