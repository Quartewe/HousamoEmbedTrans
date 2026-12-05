#include "housamo.hpp"
#include "runtime/continuation_player.hpp"
#include "runtime/lah_font.hpp"
#include "shadowhook.h"
#include <chrono>
#include <cstring>
#include <link.h>
#include <limits>
#include <thread>

namespace het::runtime {
namespace {
LoadedImage image;
size_t method_pointer_offset = 0;
std::unique_ptr<const RuntimeSnapshot> snapshot;
HookBatch hooks;
std::atomic<bool> enabled{false};
std::atomic<bool> bootstrap_prepared{false};
std::once_flag unity_once;

struct ImageSearch { LoadedImage image; size_t matches = 0; std::string error; };
int CollectImage(dl_phdr_info* info, size_t, void* opaque) {
    if (!info->dlpi_name) return 0;
    const char* name = std::strrchr(info->dlpi_name, '/');
    name = name ? name + 1 : info->dlpi_name;
    if (std::strcmp(name, "libil2cpp.so") != 0) return 0;
    auto& found = *static_cast<ImageSearch*>(opaque);
    ++found.matches;
    for (size_t i = 0; i < info->dlpi_phnum; ++i) {
        const auto& ph = info->dlpi_phdr[i];
        if (ph.p_vaddr > UINTPTR_MAX - info->dlpi_addr
            || ph.p_memsz > UINTPTR_MAX - info->dlpi_addr - ph.p_vaddr) {
            found.error = "libil2cpp.so program-header address overflow";
            return 1;
        }
        const uintptr_t start = info->dlpi_addr + ph.p_vaddr;
        if (ph.p_type == PT_LOAD && (ph.p_flags & PF_R) && ph.p_memsz) {
            MappedMemoryRange range{start, start + ph.p_memsz, reinterpret_cast<const uint8_t*>(start)};
            found.image.readable.push_back(range);
            if (!(ph.p_flags & PF_W)) found.image.readonly.push_back(range);
            if (ph.p_flags & PF_X) found.image.executable.push_back(range);
        } else if (ph.p_type == PT_GNU_EH_FRAME) {
            if (found.image.eh_header) found.error = "multiple PT_GNU_EH_FRAME headers";
            found.image.eh_header = start;
            found.image.eh_size = ph.p_memsz;
        }
    }
    return 0;
}
} // namespace

bool FindLoadedImage(LoadedImage& out, std::string& error) {
    ImageSearch found;
    dl_iterate_phdr(CollectImage, &found);
    if (found.matches == 0) return false;
    if (found.matches != 1) found.error = "multiple loaded libil2cpp.so images";
    if (found.image.executable.empty() || !found.image.eh_header || !found.image.eh_size)
        found.error = "libil2cpp.so: executable PT_LOAD or PT_GNU_EH_FRAME missing";
    if (!found.error.empty()) { error = found.error; return false; }
    out = std::move(found.image);
    return true;
}
bool LoadedImage::Executable(uintptr_t address, size_t length) const {
    for (const auto& range : executable)
        if (address >= range.vaddr_start && address < range.vaddr_end
            && length <= range.vaddr_end - address) return true;
    return false;
}
bool LoadedImage::Bounds(uintptr_t entry, EhFrameFunctionBounds& out, std::string& error) const {
    for (const auto& range : executable) {
        if (entry < range.vaddr_start || entry >= range.vaddr_end) continue;
        out = ResolveEhFrameFunctionBounds({eh_header, eh_size, readonly.data(), readonly.size(),
                                           entry, range.vaddr_start, range.vaddr_end});
        if (!out.ok) { error = "untrusted FDE: " + out.error; return false; }
        return true;
    }
    error = "method outside executable libil2cpp.so PT_LOAD";
    return false;
}
const RuntimeSnapshot& Snapshot() { return *snapshot; }
bool BusinessEnabled() { return enabled.load(std::memory_order_acquire); }

void StartRuntime() {
    std::string error;
    bool found = false;
    for (int i = 0; i < 30 && error.empty(); ++i) {
        if (FindLoadedImage(image, error)) { found = true; break; }
        if (error.empty()) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (!found) {
        ReportInitializationResult(false, error.empty() ? "libil2cpp.so loaded image timed out" : error);
        return;
    }
    void* handle = shadowhook_dlopen("libil2cpp.so");
    void* invoke = handle ? shadowhook_dlsym(handle, "il2cpp_runtime_invoke") : nullptr;
    if (handle) shadowhook_dlclose(handle);
    if (!invoke || !image.Executable(reinterpret_cast<uintptr_t>(invoke))) {
        ReportInitializationResult(false, "il2cpp_runtime_invoke missing from loaded executable image");
        return;
    }
    // This reads only instructions/FDEs, before ShadowHook can rewrite the
    // export stub or its destination. No metadata API is called on InitThread.
    if (!ResolveMethodPointerOffset(image, reinterpret_cast<uintptr_t>(invoke), method_pointer_offset, error)) {
        ReportInitializationResult(false, error);
        return;
    }
    bootstrap_prepared.store(true, std::memory_order_release);
    if (!StartQuestWriter(invoke, image, error)) {
        ReportInitializationResult(false, error);
    }
}
void InitializeOnUnityThread() {
    if (!bootstrap_prepared.load(std::memory_order_acquire)) return;
    std::call_once(unity_once, [] {
        std::string error;
        auto built = BuildSnapshot(image, method_pointer_offset, error);
        if (!built) { ReportInitializationResult(false, error); return; }
        snapshot = std::move(built); // const owner; no mutable alias escapes the builder.
        if (!InitQuestWriterRuntime(error) || !InstallCoreHooks(hooks, error)
            || !InstallChoiceBack(hooks, error) || !het::continuation::Install(hooks, error)
            || !InstallLahFontHook(hooks, error)) {
            hooks.Rollback(error);
            ReportInitializationResult(false, error);
            return;
        }
        // The sole publication point. Every callback samples this before doing
        // any HET work; acquire also publishes snapshot and original pointers.
        enabled.store(true, std::memory_order_release);
        ReportInitializationResult(true, "");
    });
}
} // namespace het::runtime
