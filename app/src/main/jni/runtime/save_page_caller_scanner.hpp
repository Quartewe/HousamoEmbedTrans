#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace het::runtime {

// Pure read-only mapped memory range used by ELF .eh_frame_hdr / .eh_frame
// parsing. In-process callers pass PT_LOAD ranges with data == vaddr_start;
// offline verifiers pass file-backed PT_LOAD buffers.
struct MappedMemoryRange {
    uintptr_t vaddr_start = 0;
    uintptr_t vaddr_end = 0;
    const uint8_t* data = nullptr;
};

struct EhFrameResolveInput {
    uintptr_t eh_frame_hdr_vaddr = 0;
    size_t eh_frame_hdr_size = 0;
    const MappedMemoryRange* ranges = nullptr;
    size_t range_count = 0;
    uintptr_t function_start = 0;
    uintptr_t exec_segment_start = 0;
    uintptr_t exec_segment_end = 0;
};

struct EhFrameFunctionBounds {
    bool ok = false;
    uintptr_t start = 0;
    uintptr_t end = 0;
    std::string error;
};

enum class SavePageCallKind {
    kNone = 0,
    kVirtualVtableBlr,
    kDirectBl,
};

struct SavePageCallerScanInput {
    const uint32_t* instructions = nullptr;
    size_t instruction_count = 0;
    uintptr_t function_start = 0;
    uintptr_t enable_save_on_page_top = 0;
    uintptr_t check_system_data_write = 0;
    uintptr_t update_auto_save_data = 0;
    uintptr_t command_is_load_end = 0;
    // Exact metadata-resolved Utage.AdvEngine.get_SaveManager() entry. Its
    // return value establishes the receiver type for a virtual save call.
    uintptr_t get_save_manager = 0;
    // Read-only PT_LOAD bytes for the bounded coroutine dispatch jump table.
    const MappedMemoryRange* ranges = nullptr;
    size_t range_count = 0;
    // Required even when the selected call uses BL: every BLR in the body
    // must still be classified before uniqueness can be established.
    uint32_t vtable_method_ptr_offset = 0;
    uint32_t vtable_method_info_offset = 0;
};

struct SavePageCallerScanResult {
    bool ok = false;
    uintptr_t save_page_caller = 0;
    uintptr_t call_address = 0;
    SavePageCallKind call_kind = SavePageCallKind::kNone;
    size_t match_count = 0;
    std::string error;
};

// Resolves the exact compiler-emitted FDE bounds [start, end) for
// function_start from PT_GNU_EH_FRAME. Pure and side-effect-free; fails closed
// if the table is missing, malformed, or does not start at function_start.
EhFrameFunctionBounds ResolveEhFrameFunctionBounds(const EhFrameResolveInput& input);

// Scans clean ARM64 bytes of AdvScenarioThread.<CoStartPage>d__*.MoveNext for
// the unique pre-command page-top AdvSaveManager.UpdateAutoSaveData(AdvEngine)
// call site strictly between EnableSaveOnPageTop and
// CheckSystemDataWriteIfChanged. Pure and side-effect-free; fails closed on
// missing anchors, zero/multiple matches, out-of-window calls, or untrusted
// bounds.
SavePageCallerScanResult ScanSavePageCaller(const SavePageCallerScanInput& input);

} // namespace het::runtime
