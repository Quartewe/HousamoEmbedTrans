#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "runtime/choice_back.hpp"
#include "runtime/save_page_caller_scanner.hpp"

struct Il2CppArrayLayout {
    size_t first_element = 0;
    int pointer_size = 0;
};

struct Il2CppListLayout {
    size_t items = 0;
    size_t size = 0;
};

struct AdvPageLayout {
    size_t current_data = 0;
    size_t engine = 0;
};

struct AdvEngineLayout {
    size_t selection_manager = 0;
};

struct AdvSelectionManagerLayout {
    size_t selections = 0;
    size_t is_showing = 0;
};

struct AdvSelectionLayout {
    size_t text = 0;
    size_t row_data = 0;
};

struct AdvUguiSelectionLayout {
    size_t text = 0;
    size_t data = 0;
};

struct AdvScenarioPageDataLayout {
    size_t command_list = 0;
    size_t text_data_list = 0;
    size_t scenario_label_data = 0;
    size_t page_no = 0;
    size_t message_window_name = 0;
};

struct ScenarioLabelDataLayout {
    size_t page_data_list = 0;
    size_t scenario_label = 0;
    size_t next = 0;
    size_t command_list = 0;
    size_t scenario_label_command = 0;
};

struct AdvScenarioDataLayout {
    size_t name = 0;
    size_t jump_data_list = 0;
    size_t scenario_labels = 0;
};

struct Il2CppDictionaryLayout {
    size_t entries = 0;
    size_t count = 0;
};

struct DictionaryEntryLayout {
    size_t hash_code = 0;
    size_t key = 0;
    size_t value = 0;
    size_t size = 0;
};

struct AdvCommandLayout {
    size_t row_data = 0;
    size_t type = 0;
};

struct StringGridRowLayout {
    size_t row_index = 0;
    size_t strings = 0;
};

struct AdvCommandCharacterLayout {
    size_t character_info = 0;
    size_t name_text = 0;
};

struct AdvCommandSelectionLayout {
    size_t jump_label = 0;
};

struct AdvCommandJumpLayout {
    size_t jump_label = 0;
};

// All method addresses are process-absolute.
struct MethodAddresses {
    uintptr_t find_scenario_data = 0;
    uintptr_t init_base = 0;
    uintptr_t init_text = 0;
    uintptr_t page_text_change = 0;
    uintptr_t message_text_changed = 0;
    uintptr_t show_selection = 0;
    uintptr_t remake_text = 0;
    uintptr_t ugui_selection_init = 0;
    uintptr_t ugui_selection_clear_all = 0;
    uintptr_t ui_text_set_text = 0;
};

struct Layout {
    Il2CppArrayLayout il2cpp_array;
    Il2CppListLayout il2cpp_list;
    AdvPageLayout adv_page;
    AdvEngineLayout adv_engine;
    AdvSelectionManagerLayout adv_selection_manager;
    AdvSelectionLayout adv_selection;
    AdvUguiSelectionLayout adv_ugui_selection;
    AdvScenarioPageDataLayout adv_scenario_page_data;
    ScenarioLabelDataLayout scenario_label_data;
    AdvScenarioDataLayout adv_scenario_data;
    Il2CppDictionaryLayout il2cpp_dictionary;
    DictionaryEntryLayout dictionary_entry;
    AdvCommandLayout adv_command;
    StringGridRowLayout string_grid_row;
    AdvCommandCharacterLayout adv_command_character;
    AdvCommandSelectionLayout adv_command_selection;
    AdvCommandJumpLayout adv_command_jump;
};


// Managed Utage calls use runtime_invoke, including boxed value results.
struct StoryLayoutMethods {
    const void* text = nullptr;
    const void* generator = nullptr;
    const void* line_height = nullptr;
    const void* refresh = nullptr;
    const void* lines = nullptr;
    const void* over = nullptr;
    const void* height = nullptr;
    const void* max_font = nullptr;
    const void* ruby = nullptr;
    const void* ruby_scale = nullptr;
    const void* letters = nullptr;
    const void* set_letters = nullptr;
};

struct RuntimeSnapshot {
    StoryLayoutMethods story_layout;
    MethodAddresses methods;
    Layout layout;
    ChoiceBackAddresses choice_back;
    int32_t (*string_length)(void*) = nullptr;
    const char16_t* (*string_chars)(void*) = nullptr;
    uint32_t (*array_length)(void*) = nullptr;
};

namespace het::runtime {
struct LoadedImage {
    std::vector<MappedMemoryRange> readable;
    std::vector<MappedMemoryRange> readonly;
    std::vector<MappedMemoryRange> executable;
    uintptr_t eh_header = 0;
    size_t eh_size = 0;
    bool Executable(uintptr_t address, size_t length = 4) const;
    bool Bounds(uintptr_t entry, EhFrameFunctionBounds& bounds, std::string& error) const;
};
bool FindLoadedImage(LoadedImage& image, std::string& error);
// Read-only instruction derivation before the bootstrap hook overwrites code.
bool ResolveMethodPointerOffset(const LoadedImage&, uintptr_t invoke, size_t& offset, std::string& error);
std::unique_ptr<const RuntimeSnapshot> BuildSnapshot(const LoadedImage&, size_t method_pointer_offset,
                                                    std::string& error);
const RuntimeSnapshot& Snapshot();
// Called from the existing ExecuteTasks pump, once on the Unity thread.
void StartRuntime();
void InitializeOnUnityThread();
void ReportInitializationResult(bool success, const std::string& error);
// Retry the retained terminal result from the existing pump / online signal.
void RetryInitializationResult();
} // namespace het::runtime
