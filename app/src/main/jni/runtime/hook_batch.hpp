#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace het::runtime {
// Only the Unity startup transaction adds or rolls back business hooks.
// Original pointers remain alive even if an unhook fails; the gate stays closed.
class HookBatch {
    struct Entry { void* stub; uintptr_t address; std::string name; };
    std::vector<Entry> entries_;
public:
    bool Add(const char* name, uintptr_t address, void* replacement, void** original,
             std::string& error);
    void Rollback(std::string& error);
};
bool BusinessEnabled();
} // namespace het::runtime
