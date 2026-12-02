#include "runtime/lah_page_rec.hpp"
#include "runtime/utage_runtime.hpp"

namespace {
using namespace het::utage;

// Lifewonders.LAH.Adv.AdvLabelInfo, ARM64. This value type is passed indirectly
// by the ABI. Keep the original label/chapter/translation metadata unchanged.
struct AdvLabelInfo {
    void* label_name;
    void* chapter_name;
    void* book_name;
    void* sheet_name;
    bool is_translated;
};
static_assert(sizeof(AdvLabelInfo) == 40);
using AddScenario = void (*)(void*, void*, AdvLabelInfo, void*);
AddScenario raw_add_scenario = nullptr;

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

void HookAddScenario(void* chapter, void* table, AdvLabelInfo info, void* method) {
    const auto epoch = capture_pause_epoch.load(std::memory_order_acquire);
    raw_add_scenario(chapter, table, info, method);
    if (!IsCurrent(epoch) || !api.Init()) return;

    Root books(api.Get(chapter, "get_DataList"));
    const int book_count = api.Int(books.Get(), "get_Count");
    const std::string requested_book = api.Text(info.book_name);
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
            AdvLabelInfo candidate = info;
            candidate.sheet_name = name.Get();
            // Reuse LAH's InitLink/constructor/dedup. BootInitChapter will then
            // register and initialize these scenarios in its normal order.
            raw_add_scenario(chapter, table, candidate, method);
        }
        LOGI("[PageRec] expanded LAH book=%s sheets=%d added=%d",
             requested_book.c_str(), sheet_count, api.Int(table, "get_Count") - before);
        return;
    }
}
} // namespace

bool InstallLahPageRecHook(std::uintptr_t address) {
    void* stub = shadowhook_hook_func_addr(reinterpret_cast<void*>(address),
        reinterpret_cast<void*>(HookAddScenario), reinterpret_cast<void**>(&raw_add_scenario));
    if (!stub) {
        const int error = shadowhook_get_errno();
        LOGE("[PageRec] LAH AddScenario hook failed: %d %s", error, shadowhook_to_errmsg(error));
        return false;
    }
    LOGI("[PageRec] LAH same-book capture enabled");
    return true;
}
