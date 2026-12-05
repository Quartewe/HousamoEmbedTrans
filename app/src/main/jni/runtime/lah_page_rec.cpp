#include "runtime/lah_page_rec.hpp"
#include "runtime/utage_runtime.hpp"
#include <array>

namespace {
using namespace het::utage;

// Startup proves the exact non-homogeneous value type is passed indirectly by
// AAPCS64. The third machine argument is its caller-owned unboxed copy.
using AddScenario = void (*)(void*, void*, void*, void*);
AddScenario raw_add_scenario = nullptr;

struct PinnedReference {
    uint32_t handle = 0;
    PinnedReference() = default;
    PinnedReference(const PinnedReference&) = delete;
    PinnedReference& operator=(const PinnedReference&) = delete;
    ~PinnedReference() { if (handle) api.gchandle_free(handle); }
    bool Hold(void* value) {
        handle = value ? api.gchandle_new(value, true) : 0;
        return !value || handle != 0;
    }
    void* Get() const { return handle ? api.gchandle_get_target(handle) : nullptr; }
};

bool IsCurrent(std::uint64_t epoch) {
    return stop_reason.load(std::memory_order_acquire) != StopReason::user_pause
        && capture_pause_epoch.load(std::memory_order_acquire) == epoch;
}

Root Item(void* list, int index) {
    void* args[] = {&index};
    void* value = nullptr;
    api.Call(list, "get_Item", 1, args, &value);
    return Root(value);
}

void HookAddScenario(void* chapter, void* table, void* info, void* method) {
    if (!het::runtime::BusinessEnabled()) return raw_add_scenario(chapter, table, info, method);
    const auto epoch = capture_pause_epoch.load(std::memory_order_acquire);
    const auto& layout = het::runtime::Snapshot().layout.lah_label_info;
    const size_t offsets[] = {layout.label_name, layout.chapter_name, layout.book_name, layout.sheet_name};
    // Preserve the by-value input before the first original call can modify
    // its own copy. uintptr_t storage supplies the startup-checked alignment.
    std::vector<uintptr_t> captured(layout.size / sizeof(uintptr_t));
    std::memcpy(captured.data(), info, layout.size);
    // Native heap bytes are not a GC root. Pin every reference in the saved
    // value until all managed calls and every independent candidate finish.
    std::array<PinnedReference, 4> references;
    bool rooted = true;
    for (size_t i = 0; i < references.size(); ++i)
        rooted = references[i].Hold(read_ptr(captured.data(), offsets[i])) && rooted;
    raw_add_scenario(chapter, table, info, method);
    if (!rooted || !IsCurrent(epoch)) return;

    Root books(api.Get(chapter, "get_DataList"));
    const int book_count = api.Int(books.Get(), "get_Count");
    const std::string requested_book = api.Text(references[2].Get());
    if (requested_book.empty()) return;
    for (int i = 0; i < book_count && IsCurrent(epoch); ++i) {
        Root book = Item(books.Get(), i);
        if (api.Text(api.Get(book.Get(), "get_BookName")) != requested_book) continue;
        Root sheets(api.Get(book.Get(), "get_ImportGridList"));
        const int sheet_count = api.Int(sheets.Get(), "get_Count");
        const int before = api.Int(table, "get_Count");
        for (int j = 0; j < sheet_count && IsCurrent(epoch); ++j) {
            Root sheet = Item(sheets.Get(), j);
            Root name(api.Get(sheet.Get(), "get_SheetName"));
            if (!name.Get()) continue;
            PinnedReference sheet_name;
            if (!sheet_name.Hold(name.Get())) return;
            std::vector<uintptr_t> candidate = captured;
            for (size_t k = 0; k < references.size(); ++k) {
                void* value = k == 3 ? sheet_name.Get() : references[k].Get();
                std::memcpy(reinterpret_cast<unsigned char*>(candidate.data()) + offsets[k], &value, sizeof(value));
            }
            // Reuse LAH's InitLink/constructor/dedup. BootInitChapter will then
            // register and initialize these scenarios in its normal order.
            raw_add_scenario(chapter, table, candidate.data(), method);
        }
        LOGI("[PageRec] expanded LAH book=%s sheets=%d added=%d",
             requested_book.c_str(), sheet_count, api.Int(table, "get_Count") - before);
        return;
    }
}
} // namespace

bool InstallLahPageRecHook(het::runtime::HookBatch& batch, std::string& error) {
    return batch.Add("LahPageRec.AdvChapterData.AddScenario", het::runtime::Snapshot().methods.chapter_add_scenario,
                     reinterpret_cast<void*>(HookAddScenario), reinterpret_cast<void**>(&raw_add_scenario), error);
}
