#include "runtime/hook_batch.hpp"
#include "shadowhook.h"

namespace het::runtime {
bool HookBatch::Add(const char* name, uintptr_t address, void* replacement,
                    void** original, std::string& error) {
    for (const auto& entry : entries_) {
        if (entry.address == address) {
            error = std::string("duplicate hook entry: ") + name + " / " + entry.name;
            return false;
        }
    }
    void* stub = shadowhook_hook_func_addr(reinterpret_cast<void*>(address), replacement, original);
    if (!stub) {
        const int code = shadowhook_get_errno();
        error = std::string("hook ") + name + ": " + std::to_string(code) + " " + shadowhook_to_errmsg(code);
        return false;
    }
    entries_.push_back({stub, address, name});
    return true;
}
void HookBatch::Rollback(std::string& error) {
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        const int code = shadowhook_unhook(it->stub);
        if (code != 0) error += "; unhook " + it->name + ": " + std::to_string(code)
            + " " + shadowhook_to_errmsg(code);
    }
    // Keep the record and original pointers for the process lifetime on failure.
}
} // namespace het::runtime
