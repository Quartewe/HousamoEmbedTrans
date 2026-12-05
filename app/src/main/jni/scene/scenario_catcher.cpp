#include "housamo.hpp"
#include "translation/native_translation_pipeline.hpp"
#include "block_queue.hpp"
#include "scene/page_rec.hpp"
#include "runtime/continuation_source.hpp"
#include "runtime/continuation_player.hpp"
#include "shadowhook.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <thread>

std::atomic<StopReason> stop_reason{StopReason::none};
std::atomic<std::uint64_t> capture_pause_epoch{0};
std::mutex capture_transition_mutex;
static std::mutex caught_mutex;
// Keep the capture generation with each de-duplication marker.  A worker
// from an older generation may finish after pause has cleared the map and a
// newer generation has inserted the same scenario key.  Epoch matching keeps
// the old worker from erasing the newer marker on a late parse failure.
static std::unordered_map<uintptr_t, std::uint64_t> caught_scenarios;

void SetCapturePaused(bool paused) {
    std::lock_guard<std::mutex> transition_lock(capture_transition_mutex);
    if (paused) {
        // Publish the pause latch before advancing the admission boundary.
        // A producer cannot capture the new epoch while the pause is still
        // unpublished, so the queue-side checks reject work crossing it.
        stop_reason.store(StopReason::user_pause, std::memory_order_release);
        capture_pause_epoch.fetch_add(1, std::memory_order_acq_rel);
        {
            std::lock_guard<std::mutex> caught_lock(caught_mutex);
            caught_scenarios.clear();
        }
    } else {
        // Resuming does not create a new producer generation; it only opens
        // the current one after the pause-side queue clears have completed.
        stop_reason.store(StopReason::none, std::memory_order_release);
    }
    if (paused) {
        ClearNativeTranslationPipelineOnPause();
        ClearPageRecOnPause();
    }
    NotifyNativeTranslationPipelineStopChanged();
    NotifyPageRecStopChanged();
    // NotifySceneBuilderStopChanged();
}

void ResumeCapture() {
    SetCapturePaused(false);
}

namespace {

enum class ScenarioParseStatus {
    ok,
    skipped_official_translation,
    failed,
};

struct ScenarioParseOutput {
    ScenarioParseStatus status = ScenarioParseStatus::failed;
    ScenarioParseResult result;
    QuestPtrSet target_map;
    bool has_complete_official_translation = false;
};

struct ListView {
    bool ok = false;
    int size = 0;
    void* items = nullptr;
};

struct RuntimeLabelNode {
    std::string label;
    std::string next_label;
    void* label_data = nullptr;
    int page_count = 0;
};

struct RuntimeScenario {
    void* instance = nullptr;
    ScenarioResult result;
    std::unordered_map<std::string, RuntimeLabelNode> labels;
    std::vector<std::string> label_order;
};

struct ParseStats {
    int labels = 0;
    int pages = 0;
    int text = 0;
    int selection = 0;
    int jump = 0;
    int source_text = 0;
    int official_text = 0;

    bool HasCompleteOfficialTranslation() const {
        return source_text > 0 && official_text == source_text;
    }
};

struct PageParseJob {
    int label_index = -1;
    int page_index = -1;
    int page_no = -1;
    std::string label;
    void* page_data = nullptr;
};

struct OrderedJump {
    int page_index = -1;
    OrderKey order;

    std::string command_type;
    std::string target_label;
    std::string condition;
};

struct PageParseResult {
    enum class TransferKind { jump, conditionalJump, choice, beginIf, elseIf, otherwise, endIf, exit };
    struct Transfer {
        OrderKey order;
        std::vector<std::string> targets;
        TransferKind kind;
    };
    std::vector<Transfer> transfers;
    std::vector<StageState> stage_states;
    bool ok = false;
    int label_index = -1;
    int page_index = -1;
    int page_no = -1;

    ParseStats stats;

    std::vector<ItemScore> speaker_character;
    std::vector<ItemScore> show_character;
    std::vector<ItemScore> text_character;
    std::vector<AliasScore> aliases;
    std::vector<ItemScore> game_terms;

    std::vector<ProtectedToken> protect;
    std::vector<OrderedJump> jumps;
    std::vector<SceneItem> scene_items;
};

static void ForgetCaughtScenario(
    uintptr_t scenario_key,
    std::uint64_t captured_epoch) {
    std::lock_guard<std::mutex> transition_lock(capture_transition_mutex);
    std::lock_guard<std::mutex> lock(caught_mutex);
    auto found = caught_scenarios.find(scenario_key);
    if (found != caught_scenarios.end()
        && found->second == captured_epoch) {
        caught_scenarios.erase(found);
    }
}

static void AddItemScore(std::vector<ItemScore>& item, const std::string& name, float score) {
    if (name.empty() || name == "mc") {
        return;
    }

    for (auto& existing : item) {
        if (existing.item == name) {
            existing.score += score;
            return;
        }
    }
    item.push_back({name, score});
}

static void AddAlias(
    std::vector<AliasScore>& aliases,
    const std::string& pattern,
    const std::string& canonical,
    const std::string& called,
    float score) {
    if (pattern.empty() || canonical.empty()) {
        return;
    }

    for (auto& existing : aliases) {
        if (existing.pattern == pattern) {
            existing.score += score;
            return;
        }
    }
    aliases.push_back({pattern, canonical, called, score});
}

static void MergeStats(ParseStats& dst, const ParseStats& src) {
    dst.pages += src.pages;
    dst.text += src.text;
    dst.selection += src.selection;
    dst.jump += src.jump;
    dst.source_text += src.source_text;
    dst.official_text += src.official_text;
}

static void MergeScores(std::vector<ItemScore>& dst, const std::vector<ItemScore>& src) {
    for (const auto& item : src) {
        AddItemScore(dst, item.item, item.score);
    }
}

static void MergeAliases(std::vector<AliasScore>& dst, const std::vector<AliasScore>& src) {
    for (const auto& alias : src) {
        AddAlias(dst, alias.pattern, alias.canonical, alias.called, alias.score);
    }
}

template <typename T>
static void MoveAppend(std::vector<T>& dst, std::vector<T>& src) {
    dst.reserve(dst.size() + src.size());
    for (auto& item : src) {
        dst.push_back(std::move(item));
    }
}

static ListView ReadList(void* list_ptr, int max_size) {
    ListView view;
    if (!valid_ptr(list_ptr)) {
        return view;
    }

    const auto& list = het::runtime::Snapshot().layout.il2cpp_list;
    view.size = read_int(list_ptr, list.size);
    view.items = read_ptr(list_ptr, list.items);
    view.ok = view.size >= 0 && view.size <= max_size && valid_ptr(view.items);
    return view;
}

static void* ListElement(const ListView& list, int index) {
    if (!list.ok || index < 0 || index >= list.size) {
        return nullptr;
    }

    const auto& array = het::runtime::Snapshot().layout.il2cpp_array;
    return read_ptr(list.items, array.first_element + index * array.pointer_size);
}

static std::string ReadLabelName(void* label_data) {
    const auto& label_layout = het::runtime::Snapshot().layout.scenario_label_data;
    void* label_ptr = read_ptr(label_data, label_layout.scenario_label);
    return read_il2cpp_string(label_ptr);
}

static std::string ReadRowStringColumn(void* cmd_item, int column_index, void** column_array = nullptr) {
    if (column_index < 0) {
        return {};
    }

    const auto& layout = het::runtime::Snapshot().layout;
    const auto& cmd = layout.adv_command;
    const auto& row = layout.string_grid_row;
    const auto& array = layout.il2cpp_array;

    void* row_data = read_ptr(cmd_item, cmd.row_data);
    void* strings = read_ptr(row_data, row.strings);
    int len = read_array_length(strings);

    if (len <= column_index || len > 4096) {
        return {};
    }

    void* text_ptr = read_ptr(strings, array.first_element + column_index * array.pointer_size);
    if (column_array) *column_array = strings;
    return read_il2cpp_string(text_ptr);
}

// Resolve field names from the loaded game's metadata. Only API entry points
// are cached; table objects and column indices stay local to each read.
static bool ReadGridField(void* object, const char* name, void* value) {
    struct FieldApi {
        using ObjectClass = void* (*)(void*);
        using FindField = void* (*)(void*, const char*);
        using FieldValue = void (*)(void*, void*, void*);
        ObjectClass object_class = nullptr;
        FindField find_field = nullptr;
        FieldValue field_value = nullptr;

        FieldApi() {
            void* handle = shadowhook_dlopen("libil2cpp.so");
            if (!handle) return;
            object_class = reinterpret_cast<ObjectClass>(
                shadowhook_dlsym(handle, "il2cpp_object_get_class"));
            find_field = reinterpret_cast<FindField>(
                shadowhook_dlsym(handle, "il2cpp_class_get_field_from_name"));
            field_value = reinterpret_cast<FieldValue>(
                shadowhook_dlsym(handle, "il2cpp_field_get_value"));
            shadowhook_dlclose(handle);
        }
    };
    static const FieldApi api;
    if (!valid_ptr(object) || !api.object_class || !api.find_field || !api.field_value) {
        return false;
    }
    void* klass = api.object_class(object);
    void* field = klass ? api.find_field(klass, name) : nullptr;
    if (!field) return false;
    api.field_value(object, field, value);
    return true;
}

static void* ReadStoryTableHeader(void* command, int* header_index) {
    void* row = read_ptr(command, het::runtime::Snapshot().layout.adv_command.row_data);
    void* grid = nullptr;
    void* rows = nullptr;
    if (!ReadGridField(row, "grid", &grid)
        || !ReadGridField(grid, "rows", &rows)
        || !ReadGridField(grid, "headerRow", header_index)) {
        return nullptr;
    }
    ListView row_list = ReadList(rows, 1000000);
    void* header = ListElement(row_list, *header_index);
    void* strings = nullptr;
    if (!ReadGridField(header, "strings", &strings) || !valid_ptr(strings)) {
        return nullptr;
    }
    return strings;
}

static std::map<std::string,int> StageColumns(void* command) {
    int header_index = -1;
    void* header = ReadStoryTableHeader(command, &header_index);
    std::map<std::string,int> result;
    if (!header) return result;
    const auto& a = het::runtime::Snapshot().layout.il2cpp_array;
    const int count = read_array_length(header);
    if (count < 1 || count > 4096) return result;
    for (int i=0;i<count;++i) {
        const auto name=read_il2cpp_string(read_ptr(header,a.first_element+i*a.pointer_size));
        if (name == "WaitType" || (name.size()==4 && name.compare(0,3,"Arg")==0))
            result.emplace(name,i);
    }
    return result;
}

static void* FieldObject(void* owner,const char* name) {
    void* value=nullptr;
    return ReadGridField(owner,name,&value) ? value : nullptr;
}

// Read settings on the lookup thread. SceneStage contains only owned strings and values.
static void CompleteStage(SceneStage& stage,void* data_manager) {
    std::unordered_set<std::string> referenced;
    std::unordered_set<std::string> backgrounds;
    for (const auto& state : stage.states) {
        auto arg=state.parameters.find("Arg1");
        if (arg==state.parameters.end() || arg->second.empty()) continue;
        if (state.kind=="Character") referenced.insert(arg->second);
        if (state.kind=="Bg" && backgrounds.insert(arg->second).second) stage.backgrounds.push_back(arg->second);
    }
    void* settings=FieldObject(data_manager,"settingDataManager");
    auto settings_list=[&](const char* name) {
        return ReadList(FieldObject(FieldObject(settings,name),"<List>k__BackingField"),1000000);
    };
    const auto chars=settings_list("characterSetting");
    for(int i=0;chars.ok && i<chars.size;++i) {
        void* item=ListElement(chars,i);
        auto name=read_il2cpp_string(FieldObject(item,"name"));
        if(!referenced.count(name)) continue;
        auto& patterns=stage.characters[name];
        auto pattern=read_il2cpp_string(FieldObject(item,"pattern"));
        if(!pattern.empty() && std::find(patterns.begin(),patterns.end(),pattern)==patterns.end())
            patterns.push_back(std::move(pattern));
    }
    const auto layers=settings_list("layerSetting");
    for(int i=0;layers.ok && i<layers.size;++i) {
        void* item=ListElement(layers,i);
        int type=-1;
        if(!ReadGridField(item,"<Type>k__BackingField",&type) || type!=1) continue;
        auto name=read_il2cpp_string(FieldObject(item,"key"));
        float scale[3]{};
        StageLayer layer{};
        if(name.empty() || !ReadGridField(FieldObject(item,"<Horizontal>k__BackingField"),"position",&layer.x)
            || !ReadGridField(FieldObject(item,"<Vertical>k__BackingField"),"position",&layer.y)
            || !ReadGridField(item,"<Scale>k__BackingField",scale)
            || !ReadGridField(item,"<Order>k__BackingField",&layer.order)
            || !ReadGridField(item,"<FlipX>k__BackingField",&layer.flip_x)
            || !ReadGridField(item,"<FlipY>k__BackingField",&layer.flip_y)) continue;
        layer.scale_x=scale[0]; layer.scale_y=scale[1];
        stage.layers.emplace(std::move(name),layer);
    }
}

// Resolve only against this command's table. A readable header may omit an
// optional column; callers requiring Text must also check the returned index.
static bool FindStoryColumn(void* command, const char* column_name, int* column) {
    *column = -1;
    int header_index = -1;
    void* strings = ReadStoryTableHeader(command, &header_index);
    if (!valid_ptr(strings)) return false;
    const auto& array = het::runtime::Snapshot().layout.il2cpp_array;
    int count = read_array_length(strings);
    if (count <= 0 || count > 4096) return false;
    for (int index = 0; index < count; ++index) {
        std::string name = read_il2cpp_string(
            read_ptr(strings, array.first_element + index * array.pointer_size));
        if (name == column_name) {
            *column = index;
            break;
        }
    }
    return true;
}

// Missing language/Arg2 columns are empty reads. An unreadable header fails.
static bool ReadNamedRowStringColumn(
    void* command, const char* column_name, std::string* text) {
    text->clear();
    int column = -1;
    if (!FindStoryColumn(command, column_name, &column)) return false;
    *text = ReadRowStringColumn(command, column);
    return true;
}

static void LogStoryTableHeader(void* command, const std::string& scene) {
    int header_index = -1;
    void* strings = ReadStoryTableHeader(command, &header_index);
    const auto& array = het::runtime::Snapshot().layout.il2cpp_array;
    int count = read_array_length(strings);
    if (count <= 0 || count > 4096) {
        LOGW("[ScenarioCatcher] table_header scene=%s unavailable: headerRow=%d count=%d",
             scene.c_str(), header_index, count);
        return;
    }
    LOGI("[ScenarioCatcher] table_header scene=%s headerRow=%d count=%d Text=%d language_columns=by_name",
         scene.c_str(), header_index, count, FindStoryTextColumn(command));
    for (int index = 0; index < count; ++index) {
        std::string name = read_il2cpp_string(
            read_ptr(strings, array.first_element + index * array.pointer_size));
        LOGI("[ScenarioCatcher] table_header scene=%s column[%d]=%s", scene.c_str(), index, name.c_str());
    }
}

static bool IsTagStart(const std::string& raw, size_t index) {
    if (index >= raw.size() || raw[index] != '<') return false;
    if (index + 1 >= raw.size()) return false;

    unsigned char next = static_cast<unsigned char>(raw[index + 1]);
    return next == '/'
        || (next >= 'A' && next <= 'Z')
        || (next >= 'a' && next <= 'z');
}

static std::string CatchTextLabel(
    const std::string& raw,
    bool translate_ruby,
    OrderKey order,
    std::vector<ProtectedToken>& protect,
    int& protect_index) {
    if (raw.empty()) {
        return {};
    }

    std::string out;
    out.reserve(raw.size());

    bool have_start = false;
    size_t label_start = 0;

    for (size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];

        if (!have_start) {
            if (IsTagStart(raw, i)) {
                have_start = true;
                label_start = i;
            } else {
                out.push_back(c);
            }
            continue;
        }

        if (c == '>') {
            const std::string origin = raw.substr(label_start, i - label_start + 1);
            const bool is_ruby = origin == "</ruby>" || origin == "<ruby>"
                || origin.compare(0, 6, "<ruby=") == 0;
            if (translate_ruby && is_ruby) {
                // Only Ruby markup is exposed to the model. Its body remains
                // ordinary text in both modes; other tags keep exact origins.
                out += origin;
            } else {
                ProtectedToken token;
                token.order = order;
                token.label = "__HET__PT_" + std::to_string(order.label_index) + "_" + std::to_string(order.page_no) + "_" + std::to_string(protect_index++) + "__";
                token.origin = origin;
                out += token.label;
                protect.push_back(std::move(token));
            }
            have_start = false;
        }
    }

    if (have_start) {
        out += raw.substr(label_start);
    }

    return out;
}

static std::string ReadCharacterName(void* cmd_item) {
    const auto& character = het::runtime::Snapshot().layout.adv_command_character;
    void* info = read_ptr(cmd_item, character.character_info);
    void* name_text = read_ptr(info, character.name_text);
    return read_il2cpp_string(name_text);
}

static std::string ReadJumpLabel(void* cmd_item) {
    const auto& jump = het::runtime::Snapshot().layout.adv_command_jump;
    void* label_ptr = read_ptr(cmd_item, jump.jump_label);
    return read_il2cpp_string(label_ptr);
}

static std::string ReadSelectionJumpLabel(void* cmd_item) {
    const auto& selection = het::runtime::Snapshot().layout.adv_command_selection;
    void* label_ptr = read_ptr(cmd_item, selection.jump_label);
    return read_il2cpp_string(label_ptr);
}

static void FlushChoiceBlock(ChoiceBlock& choice, PageParseResult& result) {
    if (choice.branches.empty()) {
        return;
    }

    result.scene_items.emplace_back(std::move(choice));
    choice = ChoiceBlock{};
}

static size_t ChoiceOptionCount(const ChoiceBlock& choice) {
    size_t count = 0;
    for (const ChoiceBranch& branch : choice.branches) {
        count += branch.options.size();
    }
    return count;
}

static bool ParseScenarioLabels(
    void* scenario_data,
    const std::string& entry_label,
    RuntimeScenario* out) {
        
    if (!valid_ptr(scenario_data) || out == nullptr) {
        return false;
    }

    const auto& layout = het::runtime::Snapshot().layout;
    const auto& scenario = layout.adv_scenario_data;
    const auto& dict = layout.il2cpp_dictionary;
    const auto& entry = layout.dictionary_entry;
    const auto& array = layout.il2cpp_array;
    const auto& label_layout = layout.scenario_label_data;

    out->instance = scenario_data;
    out->result.entry_label = entry_label;
    out->result.scene = read_il2cpp_string(read_ptr(scenario_data, scenario.name));

    void* label_dict = read_ptr(scenario_data, scenario.scenario_labels);
    void* entries = read_ptr(label_dict, dict.entries);
    int dict_count = read_int(label_dict, dict.count);
    int entry_capacity = read_array_length(entries);

    if (dict_count <= 0 || dict_count > 8192
        || entry_capacity <= 0 || entry_capacity > 8192
        || !valid_ptr(entries)) {
        LOGE("[ScenarioCatcher] invalid scenarioLabels dict count=%d capacity=%d",
             dict_count,
             entry_capacity);
        return false;
    }

    int limit = std::min(dict_count, entry_capacity);
    uintptr_t first_entry = reinterpret_cast<uintptr_t>(entries) + array.first_element;

    for (int i = 0; i < limit; ++i) {
        void* entry_ptr = reinterpret_cast<void*>(first_entry + i * entry.size);
        int hash_code = read_int(entry_ptr, entry.hash_code);
        if (hash_code < 0) {
            continue;
        }

        void* key_ptr = read_ptr(entry_ptr, entry.key);
        void* label_data = read_ptr(entry_ptr, entry.value);
        if (!valid_ptr(label_data)) {
            continue;
        }

        std::string key = read_il2cpp_string(key_ptr);
        std::string value_label = ReadLabelName(label_data);
        std::string label = !value_label.empty() ? value_label : key;
        if (label.empty()) {
            continue;
        }

        void* next_data = read_ptr(label_data, label_layout.next);
        std::string next_label = ReadLabelName(next_data);

        ListView pages = ReadList(read_ptr(label_data, label_layout.page_data_list), 8192);

        RuntimeLabelNode runtime_node;
        runtime_node.label = label;
        runtime_node.next_label = next_label;
        runtime_node.label_data = label_data;
        runtime_node.page_count = pages.ok ? pages.size : 0;
        out->labels[label] = runtime_node;

        ScenarioLabelNode public_node;
        public_node.label = label;
        public_node.next_label = next_label;
        public_node.page_count = runtime_node.page_count;
        out->result.labels[label] = std::move(public_node);
    }

    return !out->labels.empty();
}

static void BuildLabelOrder(RuntimeScenario* scenario) {
    if (scenario == nullptr || scenario->labels.empty()) {
        return;
    }

    std::string start = scenario->result.scene;
    if (scenario->labels.find(start) == scenario->labels.end()) {
        start = scenario->result.entry_label;
    }

    if (scenario->labels.find(start) == scenario->labels.end()) {
        start = scenario->labels.begin()->first;
        LOGW("[ScenarioCatcher] neither scenario name nor entry label found, fallback=%s",
             start.c_str());
    }

    std::unordered_set<std::string> visited;
    std::string current = start;

    while (!current.empty() && scenario->label_order.size() < scenario->labels.size()) {
        if (!visited.insert(current).second) {
            LOGW("[ScenarioCatcher] label Next loop at %s", current.c_str());
            break;
        }

        auto it = scenario->labels.find(current);
        if (it == scenario->labels.end()) {
            LOGW("[ScenarioCatcher] missing Next target %s", current.c_str());
            break;
        }

        scenario->label_order.push_back(current);
        current = it->second.next_label;
    }

    std::vector<std::string> unvisited;
    for (const auto& pair : scenario->labels) {
        if (visited.find(pair.first) == visited.end()) {
            unvisited.push_back(pair.first);
        }
    }

    std::sort(unvisited.begin(), unvisited.end());
    for (const auto& label : unvisited) {
        LOGW("[ScenarioCatcher] append unvisited label=%s", label.c_str());
        scenario->label_order.push_back(label);
    }

    scenario->result.label_order = scenario->label_order;
}

struct LabelBlock {
    std::string label;
    std::string next_label;
    std::vector<OrderedJump> jumps;
    std::vector<SceneItem> scene_items;

    std::string continuation;
    bool has_terminal_jump = false;
};

static constexpr const char* kVirtualExit = "\x1fHET_VIRTUAL_EXIT";

// Extraction can nest a whole single-target branch under a choice. Playback
// instead needs the earliest actual label shared by its original routes.
static void BuildContinuationFlow(const std::vector<PageParseResult>& pages,
                                  const std::vector<LabelBlock>& labels,
                                  const std::unordered_map<std::string, size_t>& indices,
                                  ScenarioParseResult& parsed) {
    auto index = [&](const std::string& label) {
        auto found = indices.find(label);
        return found == indices.end() ? -1 : static_cast<int>(found->second);
    };
    auto& flow = parsed.continuation_flow;
    flow.resize(labels.size());
    using Kind = PageParseResult::TransferKind;
    struct Conditional {
        bool entered;
        bool fallsThrough = false;
        bool hasElse = false;
    };
    std::vector<std::vector<Conditional>> conditions(labels.size());
    std::vector<bool> reachable(labels.size(), true);
    for (const auto& page : pages) {
        const int label = page.label_index;
        auto& current = flow[label];
        for (const auto& transfer : page.transfers) {
            auto& stack = conditions[label];
            if (reachable[label] && current.stop.label_index < 0) {
                current.stop = transfer.order;
                if (transfer.kind == Kind::jump)
                    current.next_context = index(transfer.targets.front());
            }
            if (transfer.kind == Kind::beginIf) {
                stack.push_back({reachable[label]});
                continue;
            }
            if (transfer.kind == Kind::elseIf || transfer.kind == Kind::otherwise || transfer.kind == Kind::endIf) {
                if (stack.empty()) {
                    current.targets.push_back(-1);
                    continue;
                }
                auto& arm = stack.back();
                arm.fallsThrough |= reachable[label];
                if (transfer.kind == Kind::endIf) {
                    reachable[label] = arm.fallsThrough || (arm.entered && !arm.hasElse);
                    stack.pop_back();
                } else {
                    reachable[label] = arm.entered;
                    arm.hasElse = transfer.kind == Kind::otherwise;
                }
                continue;
            }
            if (!reachable[label]) continue;
            for (const auto& target : transfer.targets) current.targets.push_back(index(target));
            reachable[label] = transfer.kind == Kind::conditionalJump;
        }
    }
    for (size_t i = 0; i < labels.size(); ++i) {
        int next = index(labels[i].next_label);
        if (!conditions[i].empty()) flow[i].targets.push_back(-1);
        if (reachable[i]) flow[i].targets.push_back(next);
        if (flow[i].stop.label_index < 0) flow[i].next_context = next;
    }
}

static bool OrderedJumpLess(const OrderedJump& a, const OrderedJump& b) {
    if (a.page_index != b.page_index) {
        return a.page_index < b.page_index;
    }
    if (a.order.page_no != b.order.page_no) {
        return a.order.page_no < b.order.page_no;
    }
    if (a.order.cmd_index != b.order.cmd_index) {
        return a.order.cmd_index < b.order.cmd_index;
    }
    return a.order.sub_index < b.order.sub_index;
}

static bool InitializeContinuation(LabelBlock* block) {
    if (block == nullptr) {
        return false;
    }

    std::sort(block->jumps.begin(), block->jumps.end(), OrderedJumpLess);
    for (const OrderedJump& jump : block->jumps) {
        if (jump.command_type != "Jump") {
            LOGW("[ScenarioCatcher] unsupported jump kind label=%s type=%s target=%s",
                 block->label.c_str(),
                 jump.command_type.c_str(),
                 jump.target_label.c_str());
            return false;
        }
    }

    for (auto it = block->jumps.rbegin(); it != block->jumps.rend(); ++it) {
        if (it->command_type == "Jump"
            && it->condition.empty()
            && !it->target_label.empty()) {
            block->continuation = it->target_label;
            block->has_terminal_jump = true;
            return true;
        }
    }

    block->continuation = block->next_label;
    return true;
}

static bool BuildContinuationChain(
    const std::string& start,
    const std::string& stop,
    const std::vector<LabelBlock>& blocks,
    const std::unordered_map<std::string, size_t>& label_indices,
    std::vector<std::string>* out,
    bool* closed_loop = nullptr) {
    if (start.empty() || stop.empty() || out == nullptr) {
        return false;
    }
    if (closed_loop != nullptr) {
        *closed_loop = false;
    }

    std::unordered_set<std::string> visited;
    std::string current = start;

    for (size_t step = 0; step <= blocks.size() + 1; ++step) {
        if (current == stop) {
            out->push_back(stop);
            return true;
        }

        if (current.empty() || current == kVirtualExit) {
            if (stop == kVirtualExit) {
                out->emplace_back(kVirtualExit);
                return true;
            }
            return false;
        }

        if (!visited.insert(current).second) {
            // Keep the finite prefix for merge analysis. A backedge does not
            // require another copy of its text, nor imply a real exit.
            if (closed_loop != nullptr) {
                *closed_loop = true;
            }
            return true;
        }

        out->push_back(current);

        auto it = label_indices.find(current);
        if (it == label_indices.end()) {
            if (stop == kVirtualExit) {
                out->emplace_back(kVirtualExit);
                return true;
            }
            return false;
        }

        current = blocks[it->second].continuation;
    }

    return false;
}

static bool FindChoiceMerge(
    const ChoiceBlock& choice,
    const std::string& stop,
    bool single_target_uses_stop,
    const std::vector<LabelBlock>& blocks,
    const std::unordered_map<std::string, size_t>& label_indices,
    std::string* merge_label) {
    if (choice.branches.empty() || stop.empty() || merge_label == nullptr) {
        return false;
    }

    if (choice.branches.size() == 1) {
        const ChoiceBranch& branch = choice.branches.front();
        if (branch.target_label.empty() || branch.options.empty()) {
            return false;
        }
        *merge_label = single_target_uses_stop ? stop : branch.target_label;
        return true;
    }

    std::vector<std::vector<std::string>> chains;
    chains.reserve(choice.branches.size());
    bool has_closed_loop = false;

    for (const ChoiceBranch& branch : choice.branches) {
        if (branch.target_label.empty() || branch.options.empty()) {
            return false;
        }

        std::vector<std::string> chain;
        chain.reserve(blocks.size() + 1);
        bool closed_loop = false;
        if (!BuildContinuationChain(
                branch.target_label,
                stop,
                blocks,
                label_indices,
                &chain,
                &closed_loop)) {
            return false;
        }
        has_closed_loop = has_closed_loop || closed_loop;
        chains.push_back(std::move(chain));
    }

    std::vector<std::unordered_set<std::string>> reachable;
    reachable.reserve(chains.size() - 1);
    for (size_t i = 1; i < chains.size(); ++i) {
        reachable.emplace_back(chains[i].begin(), chains[i].end());
    }

    for (const std::string& candidate : chains.front()) {
        bool common = true;
        for (const auto& labels : reachable) {
            if (labels.find(candidate) == labels.end()) {
                common = false;
                break;
            }
        }

        if (common) {
            *merge_label = candidate;
            return true;
        }
    }

    // Disjoint cyclic branches need not have a common successor. The outer
    // boundary limits extraction; BuildRange stops the repeated visit itself.
    if (has_closed_loop) {
        *merge_label = stop;
        return true;
    }
    return false;
}

static bool FindIfMerge(
    const std::string& true_start,
    const std::string& false_start,
    const std::string& stop,
    const std::vector<LabelBlock>& blocks,
    const std::unordered_map<std::string, size_t>& label_indices,
    std::string* merge_label) {
    if (true_start.empty()
        || false_start.empty()
        || stop.empty()
        || merge_label == nullptr) {
        return false;
    }

    std::vector<std::string> true_chain;
    true_chain.reserve(blocks.size() + 1);
    bool true_loop = false;
    if (!BuildContinuationChain(
            true_start,
            stop,
            blocks,
            label_indices,
            &true_chain,
            &true_loop)) {
        return false;
    }

    std::vector<std::string> false_chain;
    false_chain.reserve(blocks.size() + 1);
    bool false_loop = false;
    if (false_start == kVirtualExit) {
        false_chain.emplace_back(kVirtualExit);
    } else if (!BuildContinuationChain(
            false_start,
            stop,
            blocks,
            label_indices,
            &false_chain,
            &false_loop)) {
        return false;
    }

    const std::unordered_set<std::string> false_reachable(
        false_chain.begin(),
        false_chain.end());

    for (const std::string& candidate : true_chain) {
        if (false_reachable.find(candidate) != false_reachable.end()) {
            *merge_label = candidate;
            return true;
        }
    }

    if (true_loop || false_loop) {
        *merge_label = stop;
        return true;
    }
    return false;
}

static std::string MergeIfConditions(
    const std::string& first,
    const std::string& second) {
    if (first.empty() || first == second) {
        return second.empty() ? first : second;
    }
    if (second.empty()) {
        return first;
    }

    return "(" + first + ")||(" + second + ")";
}

static void CoalesceParallelIfEdges(LabelBlock* block) {
    if (block == nullptr || block->scene_items.size() < 2) {
        return;
    }

    std::vector<SceneItem> normalized;
    normalized.reserve(block->scene_items.size());

    std::unordered_map<std::string, size_t> target_indices;
    target_indices.reserve(block->scene_items.size());

    for (SceneItem& item : block->scene_items) {
        IfBlock* current = std::get_if<IfBlock>(&item.value);
        if (current == nullptr || current->target_label.empty()) {
            normalized.emplace_back(std::move(item));
            continue;
        }

        auto [target_it, inserted] = target_indices.emplace(
            current->target_label,
            normalized.size());
        if (inserted) {
            normalized.emplace_back(std::move(item));
            continue;
        }

        IfBlock* existing = std::get_if<IfBlock>(
            &normalized[target_it->second].value);
        if (existing == nullptr) {
            target_it->second = normalized.size();
            normalized.emplace_back(std::move(item));
            continue;
        }

        existing->condition = MergeIfConditions(
            existing->condition,
            current->condition);

        LOGD("[ScenarioCatcher] coalesced if owner=%s target=%s condition=%s",
             block->label.c_str(),
             existing->target_label.c_str(),
             existing->condition.c_str());
    }

    block->scene_items = std::move(normalized);
}

static const char* DisplayLabel(const std::string& label) {
    return label == kVirtualExit ? "<exit>" : label.c_str();
}

static std::string OutputLabel(const std::string& label) {
    return label == kVirtualExit ? std::string() : label;
}

static bool AnalyzeLabelBlocks(
    std::vector<LabelBlock>* blocks,
    const std::unordered_map<std::string, size_t>& label_indices) {
    if (blocks == nullptr) {
        return false;
    }

    for (LabelBlock& block : *blocks) {
        CoalesceParallelIfEdges(&block);
    }

    for (size_t reverse_index = blocks->size(); reverse_index > 0; --reverse_index) {
        LabelBlock& block = (*blocks)[reverse_index - 1];
        bool continuation_from_choice = false;

        for (size_t item_index = block.scene_items.size(); item_index > 0; --item_index) {
            SceneItem& item = block.scene_items[item_index - 1];

            if (ChoiceBlock* choice = std::get_if<ChoiceBlock>(&item.value)) {
                std::string merge_label;
                if (!FindChoiceMerge(
                        *choice,
                        kVirtualExit,
                        false,
                        *blocks,
                        label_indices,
                        &merge_label)) {
                    LOGW("[ScenarioCatcher] no common merge for choice label=%s page=%d cmd=%d",
                         block.label.c_str(),
                         choice->order.page_no,
                         choice->order.cmd_index);
                    return false;
                }

                choice->merge_label = OutputLabel(merge_label);
                if (!block.has_terminal_jump && !continuation_from_choice) {
                    block.continuation = OutputLabel(merge_label);
                    continuation_from_choice = true;
                }

                LOGD("[ScenarioCatcher] choice analyzed label=%s merge=%s branches=%zu",
                     block.label.c_str(),
                     DisplayLabel(merge_label),
                     choice->branches.size());
                continue;
            }

            if (IfBlock* if_block = std::get_if<IfBlock>(&item.value)) {
                const std::string false_start = block.continuation.empty()
                    ? std::string(kVirtualExit)
                    : block.continuation;
                std::string merge_label;
                if (!FindIfMerge(
                        if_block->target_label,
                        false_start,
                        kVirtualExit,
                        *blocks,
                        label_indices,
                        &merge_label)) {
                    LOGW("[ScenarioCatcher] no common merge for if owner=%s target=%s false=%s condition=%s",
                         block.label.c_str(),
                         if_block->target_label.c_str(),
                         DisplayLabel(false_start),
                         if_block->condition.c_str());
                    return false;
                }

                if_block->merge_label = OutputLabel(merge_label);
                LOGD("[ScenarioCatcher] if analyzed label=%s target=%s merge=%s",
                     block.label.c_str(),
                     if_block->target_label.c_str(),
                     DisplayLabel(merge_label));
            }
        }
    }

    return true;
}

struct ForwardBuildContext {
    std::vector<LabelBlock>* blocks = nullptr;
    const std::unordered_map<std::string, size_t>* label_indices = nullptr;
    std::unordered_map<size_t, std::string> owners;
    std::unordered_set<size_t> active;
    // Only share text within one root traversal. Separate leftover roots keep
    // their existing conflict policy until that behavior is addressed.
    std::unordered_set<size_t> root_visited;
};

struct ActiveRangeGuard {
    std::unordered_set<size_t>* active = nullptr;
    std::vector<size_t> labels;

    ~ActiveRangeGuard() {
        if (active == nullptr) {
            return;
        }
        for (size_t index : labels) {
            active->erase(index);
        }
    }
};

static bool BuildRange(
    const std::string& start,
    const std::string& stop,
    const std::string& owner_path,
    ForwardBuildContext* context,
    std::vector<SceneItem>* out);

static std::string BranchOwnerPath(
    const std::string& owner_path,
    const char* kind,
    const std::string& owner_label,
    const std::string& target_label) {
    return owner_path + "/" + kind + "(" + owner_label + ")->" + target_label;
}

static bool MaterializeChoice(
    const std::string& owner_label,
    const std::string& outer_stop,
    const std::string& owner_path,
    ChoiceBlock* choice,
    ForwardBuildContext* context,
    std::string* resume_label) {
    if (choice == nullptr
        || context == nullptr
        || context->blocks == nullptr
        || context->label_indices == nullptr
        || resume_label == nullptr) {
        return false;
    }

    std::string merge_label;
    if (!FindChoiceMerge(
            *choice,
            outer_stop,
            true,
            *context->blocks,
            *context->label_indices,
            &merge_label)) {
        LOGW("[ScenarioCatcher] no bounded merge for choice owner=%s stop=%s page=%d cmd=%d",
             owner_label.c_str(),
             DisplayLabel(outer_stop),
             choice->order.page_no,
             choice->order.cmd_index);
        return false;
    }

    choice->merge_label = OutputLabel(merge_label);
    for (ChoiceBranch& branch : choice->branches) {
        branch.following_text.clear();
        const std::string branch_owner = BranchOwnerPath(
            owner_path,
            "choice",
            owner_label,
            branch.target_label);
        if (!BuildRange(
                branch.target_label,
                merge_label,
                branch_owner,
                context,
                &branch.following_text)) {
            LOGW("[ScenarioCatcher] failed choice range owner=%s target=%s merge=%s",
                 owner_label.c_str(),
                 branch.target_label.c_str(),
                 DisplayLabel(merge_label));
            return false;
        }

        LOGD("[ScenarioCatcher] choice branch materialized owner=%s target=%s options=%zu items=%zu",
             owner_label.c_str(),
             branch.target_label.c_str(),
             branch.options.size(),
             branch.following_text.size());
    }

    *resume_label = merge_label;
    LOGD("[ScenarioCatcher] choice materialized label=%s merge=%s branches=%zu",
         owner_label.c_str(),
         DisplayLabel(merge_label),
         choice->branches.size());
    return true;
}

static bool BoundIfMergeToRange(
    const IfBlock& if_block,
    const std::string& outer_stop,
    const ForwardBuildContext& context,
    std::string* merge_label) {
    if (if_block.target_label.empty()
        || outer_stop.empty()
        || context.blocks == nullptr
        || context.label_indices == nullptr
        || merge_label == nullptr) {
        return false;
    }

    const std::string analyzed_merge = if_block.merge_label.empty()
        ? std::string(kVirtualExit)
        : if_block.merge_label;
    if (outer_stop == kVirtualExit) {
        *merge_label = analyzed_merge;
        return true;
    }

    std::vector<std::string> chain;
    chain.reserve(context.blocks->size() + 1);
    if (!BuildContinuationChain(
            if_block.target_label,
            outer_stop,
            *context.blocks,
            *context.label_indices,
            &chain)) {
        return false;
    }

    *merge_label = std::find(chain.begin(), chain.end(), analyzed_merge) != chain.end()
        ? analyzed_merge
        : outer_stop;
    return true;
}

static bool MaterializeIf(
    const std::string& owner_label,
    const std::string& outer_stop,
    const std::string& owner_path,
    IfBlock* if_block,
    ForwardBuildContext* context) {
    if (if_block == nullptr || context == nullptr) {
        return false;
    }

    std::string merge_label;
    if (!BoundIfMergeToRange(*if_block, outer_stop, *context, &merge_label)) {
        LOGW("[ScenarioCatcher] invalid bounded if owner=%s target=%s stop=%s condition=%s",
             owner_label.c_str(),
             if_block->target_label.c_str(),
             DisplayLabel(outer_stop),
             if_block->condition.c_str());
        return false;
    }

    if_block->merge_label = OutputLabel(merge_label);
    if_block->following_text.clear();
    const std::string branch_owner = BranchOwnerPath(
        owner_path,
        "if",
        owner_label,
        if_block->target_label);
    if (!BuildRange(
            if_block->target_label,
            merge_label,
            branch_owner,
            context,
            &if_block->following_text)) {
        LOGW("[ScenarioCatcher] failed if range owner=%s target=%s merge=%s condition=%s",
             owner_label.c_str(),
             if_block->target_label.c_str(),
             DisplayLabel(merge_label),
             if_block->condition.c_str());
        return false;
    }

    LOGD("[ScenarioCatcher] if materialized label=%s target=%s merge=%s items=%zu",
         owner_label.c_str(),
         if_block->target_label.c_str(),
         DisplayLabel(merge_label),
         if_block->following_text.size());
    return true;
}

static bool BuildRange(
    const std::string& start,
    const std::string& stop,
    const std::string& owner_path,
    ForwardBuildContext* context,
    std::vector<SceneItem>* out) {
    if (start.empty()
        || stop.empty()
        || context == nullptr
        || context->blocks == nullptr
        || context->label_indices == nullptr
        || out == nullptr) {
        return false;
    }

    ActiveRangeGuard active_guard;
    active_guard.active = &context->active;
    std::string current = start;

    for (size_t step = 0; step <= context->blocks->size() + 1; ++step) {
        if (current == stop) {
            return true;
        }

        if (current.empty() || current == kVirtualExit) {
            if (stop == kVirtualExit) {
                return true;
            }
            LOGW("[ScenarioCatcher] range ended before stop owner=%s stop=%s",
                 owner_path.c_str(),
                 DisplayLabel(stop));
            return false;
        }

        auto label_it = context->label_indices->find(current);
        if (label_it == context->label_indices->end()) {
            if (stop == kVirtualExit) {
                return true;
            }
            LOGW("[ScenarioCatcher] range missing label owner=%s label=%s stop=%s",
                 owner_path.c_str(),
                 current.c_str(),
                 DisplayLabel(stop));
            return false;
        }

        const size_t label_index = label_it->second;
        LabelBlock& block = (*context->blocks)[label_index];

        if (context->active.find(label_index) != context->active.end()) {
            LOGD("[ScenarioCatcher] repeated active label, stopping expansion owner=%s label=%s stop=%s",
                 owner_path.c_str(),
                 block.label.c_str(),
                 DisplayLabel(stop));
            return true;
        }

        auto owner_it = context->owners.find(label_index);
        if (owner_it != context->owners.end()) {
            if (context->root_visited.find(label_index) != context->root_visited.end()) {
                // The first path owns the text; later paths retain their jump
                // metadata without moving or copying that text a second time.
                LOGD("[ScenarioCatcher] shared label already expanded owner=%s label=%s existing_owner=%s",
                     owner_path.c_str(), block.label.c_str(), owner_it->second.c_str());
                return true;
            }
            LOGW("[ScenarioCatcher] label ownership conflict owner=%s label=%s existing_owner=%s stop=%s",
                 owner_path.c_str(),
                 block.label.c_str(),
                 owner_it->second.c_str(),
                 DisplayLabel(stop));
            return false;
        }

        context->owners.emplace(label_index, owner_path);
        context->root_visited.insert(label_index);
        context->active.insert(label_index);
        active_guard.labels.push_back(label_index);

        bool has_choice_resume = false;
        std::string choice_resume;
        for (SceneItem& item : block.scene_items) {
            if (ChoiceBlock* choice = std::get_if<ChoiceBlock>(&item.value)) {
                if (!MaterializeChoice(
                        block.label,
                        stop,
                        owner_path,
                        choice,
                        context,
                        &choice_resume)) {
                    return false;
                }
                has_choice_resume = true;
            } else if (IfBlock* if_block = std::get_if<IfBlock>(&item.value)) {
                if (!MaterializeIf(
                        block.label,
                        stop,
                        owner_path,
                        if_block,
                        context)) {
                    return false;
                }
            }

            out->emplace_back(std::move(item));
        }
        block.scene_items.clear();

        current = !block.has_terminal_jump && has_choice_resume
            ? choice_resume
            : block.continuation;
    }

    LOGW("[ScenarioCatcher] range exceeded step limit owner=%s start=%s stop=%s",
         owner_path.c_str(),
         start.c_str(),
         DisplayLabel(stop));
    return false;
}

static bool AssembleLabelBlocks(
    std::vector<LabelBlock>* blocks,
    const std::unordered_map<std::string, size_t>& label_indices,
    std::vector<SceneItem>* out) {
    if (blocks == nullptr || out == nullptr) {
        return false;
    }

    if (!AnalyzeLabelBlocks(blocks, label_indices)) {
        return false;
    }

    ForwardBuildContext context;
    context.blocks = blocks;
    context.label_indices = &label_indices;

    size_t root_count = 0;
    for (size_t label_index = 0; label_index < blocks->size(); ++label_index) {
        if (context.owners.find(label_index) != context.owners.end()) {
            continue;
        }

        ++root_count;
        context.root_visited.clear();
        const std::string& root_label = (*blocks)[label_index].label;
        const std::string owner_path = "root:" + root_label;
        if (!BuildRange(
                root_label,
                kVirtualExit,
                owner_path,
                &context,
                out)) {
            return false;
        }
    }

    LOGI("[ScenarioCatcher] assembled label tree emitted=%zu roots=%zu items=%zu",
         context.owners.size(),
         root_count,
         out->size());
    return context.owners.size() == blocks->size();
}

// The physical Utage command is identified before either language's option numbering.
struct ProjectionRow {
    OrderKey order;
    const ChoiceBlock* group;
    const std::string* jump;
};
struct ProjectionLayout {
    std::vector<const ChoiceBlock*> groups;
    std::vector<ProjectionRow> rows;
};
static void IndexProjection(const std::vector<SceneItem>& items, ProjectionLayout& layout) {
    for (const auto& item : items) {
        if (const auto* text = std::get_if<TextItem>(&item.value)) {
            layout.rows.push_back({text->order, nullptr, nullptr});
        } else if (const auto* choice = std::get_if<ChoiceBlock>(&item.value)) {
            layout.groups.push_back(choice);
            for (const auto& branch : choice->branches) {
                for (const auto& option : branch.options)
                    layout.rows.push_back({option.order, choice, &branch.target_label});
                IndexProjection(branch.following_text, layout);
            }
        } else {
            IndexProjection(std::get<IfBlock>(item.value).following_text, layout);
        }
    }
}

static std::vector<ContinuationPosition> CompareProjectionPositions(
        const std::vector<SceneItem>& captured, const std::vector<SceneItem>& original) {
    ProjectionLayout jp, view;
    IndexProjection(original, jp);
    IndexProjection(captured, view);
    auto physical = [](OrderKey key) { key.sub_index = 0; return key; };
    std::unordered_map<OrderKey, const ProjectionRow*, OrderKeyHash> commands;
    for (const auto& row : jp.rows) {
        auto added = commands.emplace(physical(row.order), &row);
        if (!added.second) added.first->second = nullptr;
    }
    struct GroupMatch { const ChoiceBlock* original = nullptr; size_t shared = 0; bool ambiguous = false; };
    std::unordered_map<const ChoiceBlock*, GroupMatch> groups;
    std::vector<ContinuationPosition> positions;
    for (const auto& row : view.rows) {
        auto it = commands.find(physical(row.order));
        const ProjectionRow* other = it == commands.end() ? nullptr : it->second;
        if (other && (bool(row.group) != bool(other->group) ||
                      (row.jump && *row.jump != *other->jump))) other = nullptr;
        if (row.group && it != commands.end()) {
            auto& match = groups[row.group];
            if (!other || (match.original && match.original != other->group)) match.ambiguous = true;
            if (other) {
                match.original = other->group;
                ++match.shared;
            }
        }
        if (!other || !(row.order == other->order))
            positions.push_back({false, row.order, other ? other->order : OrderKey{}});
    }
    for (const ChoiceBlock* choice : view.groups) {
        auto match = groups.find(choice);
        const auto* other = match == groups.end() ? nullptr : match->second.original;
        if (other && (match->second.ambiguous || match->second.shared != ChoiceOptionCount(*other) ||
                      other->merge_label != choice->merge_label)) other = nullptr;
        if (!other || !(choice->order == other->order))
            positions.push_back({true, choice->order, other ? other->order : OrderKey{}});
    }
    return positions;
}

class ScenarioParseRunner {
public:
    explicit ScenarioParseRunner(const RuntimeScenario& scenario, bool page_rec = false,
                                 bool retain_official = false)
        : scenario_(scenario), page_rec_(page_rec), retain_official_(page_rec || retain_official),
          collect_original_(page_rec && retain_official), collect_flow_(retain_official),
          originals_((!page_rec || collect_original_) ? GetContinuationOriginalRows(scenario.instance) : nullptr) {}

    std::string RawLanguage() const {
        switch (language_mask_) {
            case 1: return "zh-cn";
            case 2: return "zh-tw";
            case 4: return "ja";
            default: return "mul";
        }
    }

    ContinuationSourceProof PageRecSource(const ScenarioParseResult& captured) const {
        if (!collect_original_) return {};
        std::string view = HashContinuationSource(EncodeContinuationSource(captured));
        if (view.empty()) return {};
        if ((language_mask_ & 3) == 0 && !raw_was_replaced_) return {view, view};
        std::string original_document;
        std::vector<ContinuationPosition> positions;
        if (different_projection_rows_) {
            // An added or missing option can change choice grouping/sub_index in the JP projection.
            // Use the ordinary parser's actual tree instead of substituting an empty string.
            ScenarioParseRunner jp(scenario_, false, true);
            auto rows = jp.Run();
            if (rows.status != ScenarioParseStatus::ok) return {};
            original_document = EncodeContinuationSource(rows.result);
            positions = CompareProjectionPositions(captured.scene_items, rows.result.scene_items);
        } else {
            original_document = EncodeContinuationSource(captured.scene_items, original_protect_, &original_texts_);
        }
        std::string original = HashContinuationSource(original_document);
        if (original.empty()) return {};
        std::string legacy = original == view ? std::string{} : HashContinuationSource(original_document, true);
        if (original != view && legacy.empty()) return {};
        return {std::move(original), std::move(view), std::move(positions), std::move(legacy)};
    }

    ScenarioParseOutput Run() {
        result_.scene = scenario_.result.scene;
        result_.stage.labels = scenario_.label_order;
        result_.entry_label = scenario_.result.entry_label;

        if (!page_rec_) StartWorkers();
        size_t submitted_jobs = SubmitJobs();

        job_queue_.Close();
        JoinWorkers();

        result_queue_.Close();
        CollectResults(submitted_jobs);

        if (Reason() != AbortReason::none) {
            LOGE("[ScenarioCatcher] parse aborted scene=%s reason=%d",
                 scenario_.result.scene.c_str(),
                 static_cast<int>(Reason()));
            return {ScenarioParseStatus::failed, {}, {}};
        }

        const bool complete_official = total_stats_.HasCompleteOfficialTranslation();
        LOGI("[ScenarioCatcher] official coverage scene=%s target=%s text=%d/%d",
             scenario_.result.scene.c_str(), g_runtime_config.target_lang.c_str(),
             total_stats_.official_text, total_stats_.source_text);
        if (complete_official && !retain_official_) {
            LOGI("[ScenarioCatcher] skipped complete official translation scene=%s entry=%s",
                 scenario_.result.scene.c_str(), scenario_.result.entry_label.c_str());
            return {ScenarioParseStatus::skipped_official_translation, {}, {}};
        }

        LOGI("[ScenarioCatcher] parsed scene=%s labels=%d/%zu pages=%d text=%d selection=%d jump=%d items=%zu",
             scenario_.result.scene.c_str(),
             total_stats_.labels,
             scenario_.labels.size(),
             total_stats_.pages,
             total_stats_.text,
             total_stats_.selection,
             total_stats_.jump,
             result_.scene_items.size());

        // Export remains complete even if task-mode targets are ambiguous.
        // An empty map prevents task/writeback admission without changing OrderKey.
        if (page_rec_ && !page_rec_targets_valid_) target_map_.clear();
        return {ScenarioParseStatus::ok, std::move(result_), std::move(target_map_),
                complete_official};
    }

private:
    enum class AbortReason : int {
        none = 0,
        paused_existing_scene = 2,
        page_parse_failed = 3,
        branch_assembly_failed = 4,
    };

    enum class TextStatus {
        ok,
        empty,
        header_unavailable,
    };

    void StartWorkers() {
        int count = g_runtime_config.scene_worker_count;
        workers_.reserve(count);

        for (int i = 0; i < count; ++i) {
            workers_.emplace_back(&ScenarioParseRunner::WorkerLoop, this);
        }
    }

    void JoinWorkers() {
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    bool IsCapturePaused() const {
        return stop_reason.load(std::memory_order_acquire) == StopReason::user_pause;
    }

    void Abort(AbortReason reason) {
        int expected = static_cast<int>(AbortReason::none);
        abort_reason_.compare_exchange_strong(
            expected,
            static_cast<int>(reason),
            std::memory_order_acq_rel
        );
    }

    bool ShouldAbort() const {
        return abort_reason_.load(std::memory_order_acquire) !=
            static_cast<int>(AbortReason::none);
    }

    AbortReason Reason() const {
        return static_cast<AbortReason>(
            abort_reason_.load(std::memory_order_acquire)
        );
    }

    size_t SubmitJobs() {
        size_t submitted_jobs = 0;

        for (size_t label_index = 0; label_index < scenario_.label_order.size(); ++label_index) {
            if (ShouldAbort()) {
                break;
            }

            if (IsCapturePaused()) {
                Abort(AbortReason::paused_existing_scene);
                break;
            }

            const std::string& label_name = scenario_.label_order[label_index];
            auto it = scenario_.labels.find(label_name);
            if (it == scenario_.labels.end()) {
                continue;
            }

            const RuntimeLabelNode& label = it->second;
            ListView pages = ReadList(
                read_ptr(label.label_data, het::runtime::Snapshot().layout.scenario_label_data.page_data_list),
                8192);
            if (!pages.ok) {
                LOGW("[ScenarioCatcher] page list invalid label=%s", label.label.c_str());
                Abort(AbortReason::page_parse_failed);
                break;
            }

            ++total_stats_.labels;

            for (int page_index = 0; page_index < pages.size; ++page_index) {
                if (ShouldAbort()) {
                    break;
                }

                if (IsCapturePaused()) {
                    Abort(AbortReason::paused_existing_scene);
                    break;
                }

                void* page_data = ListElement(pages, page_index);
                PageParseJob job;
                job.label_index = static_cast<int>(label_index);
                job.page_index = page_index;
                job.page_no = read_int(
                    page_data,
                    het::runtime::Snapshot().layout.adv_scenario_page_data.page_no
                );
                job.label = label.label;
                job.page_data = page_data;

                if (!header_logged_) {
                    // Inspect in submission order. No managed pointer is retained.
                    const auto& layout = het::runtime::Snapshot().layout;
                    ListView commands = ReadList(
                        read_ptr(page_data, layout.adv_scenario_page_data.command_list), 4096);
                    for (int i = 0; commands.ok && i < commands.size; ++i) {
                        void* command = ListElement(commands, i);
                        if (!valid_ptr(command)) continue;
                        if (read_il2cpp_string(read_ptr(command, layout.adv_command.type)) == "Text"
                            && !ReadRowStringColumn(command, FindStoryTextColumn(command)).empty()) {
                            header_logged_ = true;
                            LogStoryTableHeader(command, scenario_.result.scene);
                            break;
                        }
                    }
                }

                if (page_rec_) {
                    // Copy managed data before returning from the game hook.
                    auto result = ParsePageJob(job);
                    if (!result.ok) Abort(AbortReason::page_parse_failed);
                    result_queue_.Push(std::move(result));
                    ++submitted_jobs;
                } else if (!job_queue_.Push(std::move(job))) {
                    LOGE("[ScenarioCatcher] failed to push page job label=%s pageIndex=%d",
                         label.label.c_str(),
                         page_index);
                    Abort(AbortReason::page_parse_failed);
                    break;
                } else {
                    ++submitted_jobs;
                }
            }
        }

        return submitted_jobs;
    }

    void WorkerLoop() {
        PageParseJob job;

        while (job_queue_.Pop(&job)) {
            if (ShouldAbort()) {
                continue;
            }

            if (IsCapturePaused()) {
                Abort(AbortReason::paused_existing_scene);
                continue;
            }

            PageParseResult result = ParsePageJob(job);
            if (!result.ok) {
                Abort(AbortReason::page_parse_failed);
            }

            result_queue_.Push(std::move(result));
        }
    }

    void CollectResults(size_t submitted_jobs) {
        std::vector<PageParseResult> page_results;
        page_results.reserve(submitted_jobs);

        PageParseResult page_result;
        while (result_queue_.Pop(&page_result)) {
            page_results.push_back(std::move(page_result));
        }

        std::sort(page_results.begin(), page_results.end(),
            [](const PageParseResult& a, const PageParseResult& b) {
                if (a.label_index != b.label_index) {
                    return a.label_index < b.label_index;
                }

                if (a.page_index != b.page_index) {
                    return a.page_index < b.page_index;
                }

                return a.page_no < b.page_no;
            });

        if (ShouldAbort()) {
            return;
        }

        std::vector<LabelBlock> label_blocks;
        label_blocks.reserve(scenario_.label_order.size());

        std::unordered_map<std::string, size_t> label_indices;
        label_indices.reserve(scenario_.label_order.size());

        for (const std::string& label_name : scenario_.label_order) {
            auto runtime_it = scenario_.labels.find(label_name);
            if (runtime_it == scenario_.labels.end()) {
                LOGE("[ScenarioCatcher] ordered label missing from runtime map label=%s",
                     label_name.c_str());
                Abort(AbortReason::branch_assembly_failed);
                return;
            }

            const RuntimeLabelNode& runtime = runtime_it->second;
            LabelBlock block;
            block.label = runtime.label;
            block.next_label = runtime.next_label;

            const size_t index = label_blocks.size();
            if (!label_indices.emplace(block.label, index).second) {
                LOGE("[ScenarioCatcher] duplicate label in order label=%s", block.label.c_str());
                Abort(AbortReason::branch_assembly_failed);
                return;
            }

            label_blocks.push_back(std::move(block));
        }

        for (auto& result : page_results) {
            if (!result.ok) {
                continue;
            }

            if (result.label_index < 0
                || static_cast<size_t>(result.label_index) >= label_blocks.size()) {
                LOGE("[ScenarioCatcher] page result label index out of range index=%d size=%zu",
                     result.label_index,
                     label_blocks.size());
                Abort(AbortReason::branch_assembly_failed);
                return;
            }

            MergeStats(total_stats_, result.stats);

            MergeScores(result_.speaker_character, result.speaker_character);
            MergeScores(result_.text_character, result.text_character);
            MergeScores(result_.show_character, result.show_character);
            MergeScores(result_.game_terms, result.game_terms);

            MergeAliases(result_.aliases, result.aliases);

            MoveAppend(result_.protect, result.protect);
            MoveAppend(result_.stage.states,result.stage_states);
            LabelBlock& block = label_blocks[static_cast<size_t>(result.label_index)];
            MoveAppend(block.jumps, result.jumps);
            MoveAppend(block.scene_items, result.scene_items);
        }

        if (collect_flow_)
            BuildContinuationFlow(page_results, label_blocks, label_indices, result_);

        for (LabelBlock& block : label_blocks) {
            if (!InitializeContinuation(&block)) {
                Abort(AbortReason::branch_assembly_failed);
                return;
            }
        }

        if (!AssembleLabelBlocks(&label_blocks, label_indices, &result_.scene_items)) {
            Abort(AbortReason::branch_assembly_failed);
        }
    }

    bool SubmitQuestPtrSet(OrderKey order, void* page_data) {
        if (!valid_ptr(page_data)) {
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(target_map_mutex_);
            auto it = target_map_.find(order);
            if (it != target_map_.end()) {
                return false;
            }
            target_map_[order] = page_data;
        }
        return true;
    }

    TextStatus ReadTranslatableText(
        void* cmd_item,
        int raw_column,
        PageParseResult& result,
        OrderKey order,
        int& protect_index,
        const std::string& current_speaker,
        TextItem& item,
        void* page_data
        ) {
        const char* target_column = nullptr;

        if (g_runtime_config.target_lang == "en") {
            target_column = "English";
        } else if (g_runtime_config.target_lang == "zh-tw") {
            target_column = "ChineseTraditional";
        } else if (g_runtime_config.target_lang == "zh-cn") {
            target_column = "ChineseSimplified";
        } else {
            LOGW("[ScenarioCatcher] target lang [%s] has no official translation", g_runtime_config.target_lang.c_str());
        }

        std::string target_lang_text;
        if (target_column != nullptr) {
            if (!ReadNamedRowStringColumn(cmd_item, target_column, &target_lang_text)) {
                LOGW("[ScenarioCatcher] scene=%s cannot read table header for %s",
                     scenario_.result.scene.c_str(), target_column);
                return TextStatus::header_unavailable;
            }
        }
        const bool has_target_text = !target_lang_text.empty();
        if (!page_rec_) item.official_translation = std::move(target_lang_text);

        std::string raw_text;
        std::string japanese;
        if (page_rec_) {
            if (!ReadNamedRowStringColumn(cmd_item, "ChineseSimplified", &raw_text)) {
                LOGW("[ScenarioCatcher] scene=%s cannot read PageRec table header",
                     scenario_.result.scene.c_str());
                return TextStatus::header_unavailable;
            }
            int language = 1;
            if (raw_text.empty()) {
                if (!ReadNamedRowStringColumn(cmd_item, "ChineseTraditional", &raw_text)) {
                    LOGW("[ScenarioCatcher] scene=%s cannot read PageRec table header",
                         scenario_.result.scene.c_str());
                    return TextStatus::header_unavailable;
                }
                language = 2;
            }
            if (collect_original_ || raw_text.empty()) {
                void* column_array = nullptr;
                japanese = ReadRowStringColumn(cmd_item, raw_column, &column_array);
                if (raw_text.empty()) {
                    raw_text = japanese;
                    language = 4;
                }
                if (originals_ && originals_->Restore(column_array, japanese)) {
                    raw_was_replaced_ = true;
                    if (raw_text.empty() && !japanese.empty()) different_projection_rows_ = true;
                }
            }
            if (!raw_text.empty()) language_mask_ |= language;
        } else {
            void* column_array = nullptr;
            raw_text = ReadRowStringColumn(cmd_item, raw_column, &column_array);
            if (originals_) originals_->Restore(column_array, raw_text);
        }
        // Pair each Text/Selection source with its own target. PageRec counts its
        // localized source view, plus original rows hidden by a continuation.
        // Target-only rows cannot compensate for another row's missing translation.
        if (!raw_text.empty() || (collect_original_ && !japanese.empty())) {
            ++result.stats.source_text;
            if (has_target_text) ++result.stats.official_text;
        }
        if (raw_text.empty()) {
            return TextStatus::empty;
        }

        // 读当前显示角色
        std::string actor;
        if (!ReadNamedRowStringColumn(cmd_item, "Arg1", &actor)) return TextStatus::header_unavailable;
        for (const AcHit& ac_hit : AcScan(actor)) {
            if (ac_hit.kind == MatchKind::character) {
                AddItemScore(result.show_character, ac_hit.canonical, ac_hit.score);
            } else if (ac_hit.kind == MatchKind::term) {
                AddItemScore(result.game_terms, ac_hit.canonical, ac_hit.score);
            }
        }

        for (const AcHit& ac_hit : AcScan(raw_text)) {
            bool valid_alias = ac_hit.called.empty() || ac_hit.called == current_speaker;

            if (ac_hit.kind == MatchKind::term) {
                AddItemScore(result.game_terms, ac_hit.canonical, ac_hit.score);
                continue;
            } else if (ac_hit.kind == MatchKind::character) {
                if (ac_hit.source == AcHitSource::alias) {
                    if (valid_alias) {
                        AddAlias(result.aliases, ac_hit.matched_text, ac_hit.canonical, ac_hit.called, ac_hit.score);
                        AddItemScore(result.text_character, ac_hit.canonical, ac_hit.score);
                    }
                    continue;
                }
                AddItemScore(result.text_character, ac_hit.canonical, ac_hit.score);
            }
        }
        
        if (page_rec_) {
            if (g_runtime_config.enable_page_rec_tasks
                && !SubmitQuestPtrSet(order, page_data)) {
                page_rec_targets_valid_ = false;
                LOGW("[PageRec] writeback target unavailable scene=%s order=%d,%d,%d,%d",
                     scenario_.result.scene.c_str(), order.label_index, order.page_no,
                     order.cmd_index, order.sub_index);
            }
        } else if (!SubmitQuestPtrSet(order, page_data)) {
            LOGW("[ScenarioCatcher] SubmitQuestPtrSet failed for order: label_index=%d page_no=%d cmd_index=%d sub_index=%d",
                order.label_index, order.page_no, order.cmd_index, order.sub_index);
            return TextStatus::empty;
        }

        item.text = CatchTextLabel(
            raw_text,
            g_runtime_config.enable_ruby_translation,
            order,
            result.protect,
            protect_index);
        if (item.text.empty()) {
            return TextStatus::empty;
        }
        if (collect_original_) {
            if (japanese.empty()) {
                different_projection_rows_ = true;
            } else {
                auto jp = CatchTextLabel(japanese, g_runtime_config.enable_ruby_translation,
                                         order, original_protect_, original_protect_index_);
                if (jp != item.text) original_texts_.emplace(order, std::move(jp));
            }
        }
        return TextStatus::ok;
    }

    
    PageParseResult ParsePageJob(const PageParseJob& job) {
        PageParseResult result;
        result.label_index = job.label_index;
        result.page_index = job.page_index;
        result.page_no = job.page_no;

        void* page_data = job.page_data;
        int protect_index = 0;
        if (collect_original_) original_protect_index_ = 0;

        if (!valid_ptr(page_data)) {
            return result;
        }

        const auto& layout = het::runtime::Snapshot().layout;
        const auto& page = layout.adv_scenario_page_data;
        const auto& cmd = layout.adv_command;

        int page_no = read_int(page_data, page.page_no);
        ListView commands = ReadList(read_ptr(page_data, page.command_list), 4096);
        if (!commands.ok) {
            return result;
        }

        ++result.stats.pages;
        std::string current_speaker;
        ChoiceBlock pending_choice;

        std::vector<void*> state_rows;
        std::unordered_map<void*,std::vector<OrderKey>> row_text;

        for (int i = 0; i < commands.size; ++i) {
            void* cmd_item = ListElement(commands, i);
            if (!valid_ptr(cmd_item)) {
                continue;
            }

            std::string type = read_il2cpp_string(read_ptr(cmd_item, cmd.type));
            // Validate each table, including pages containing only control flow.
            // The index belongs only to this command, never to its page/label.
            const int raw_column = FindStoryTextColumn(cmd_item);
            if (raw_column < 0) {
                LOGW("[ScenarioCatcher] scene=%s table header unavailable or missing Text: label=%s page=%d command=%d",
                     scenario_.result.scene.c_str(), job.label.c_str(), page_no, i);
                return result;
            }
            std::string jump_condition;
            if ((type == "Jump" || type == "JumpRandom" || type == "JumpSubroutine")
                && !ReadNamedRowStringColumn(cmd_item, "Arg2", &jump_condition)) {
                LOGW("[ScenarioCatcher] scene=%s cannot read Arg2 table header: label=%s page=%d command=%d",
                     scenario_.result.scene.c_str(), job.label.c_str(), page_no, i);
                return result;
            }
            if (collect_flow_) {
                // Control flow belongs to the command even when its localized text is empty.
                using Kind = PageParseResult::TransferKind;
                OrderKey order{result.label_index, page_no, i, 0};
                auto& transfers = result.transfers;
                if (type == "Selection") {
                    if (transfers.empty() || transfers.back().kind != Kind::choice ||
                        transfers.back().order.cmd_index + static_cast<int>(transfers.back().targets.size()) != i)
                        transfers.push_back({order, {}, Kind::choice});
                    transfers.back().targets.push_back(ReadSelectionJumpLabel(cmd_item));
                } else if (type == "Jump") {
                    bool conditional = !jump_condition.empty();
                    transfers.push_back({order, {ReadJumpLabel(cmd_item)}, conditional ? Kind::conditionalJump : Kind::jump});
                } else if (type == "If") {
                    transfers.push_back({order, {}, Kind::beginIf});
                } else if (type == "ElseIf") {
                    transfers.push_back({order, {}, Kind::elseIf});
                } else if (type == "Else") {
                    transfers.push_back({order, {}, Kind::otherwise});
                } else if (type == "EndIf") {
                    transfers.push_back({order, {}, Kind::endIf});
                } else if (type == "EndScenario" || type == "EndSubroutine" || type == "EndThread" ||
                           type == "EndSceneGallery" || type == "SelectionClick" || type == "JumpRandom" ||
                           type == "JumpSubroutine" || type == "JumpSubroutineRandom") {
                    transfers.push_back({order, {""}, Kind::exit});
                }
            }
            void* row=read_ptr(cmd_item,cmd.row_data);
            if (row && (type=="Character" || type=="CharacterOff" || type=="Bg" || type=="BgOff")) {
                const auto columns=StageColumns(cmd_item);
                StageState state{{result.label_index,page_no,i,0},{},type,{}};
                for(const auto& col:columns) state.parameters.emplace(col.first,ReadRowStringColumn(cmd_item,col.second));
                if(type!="Character" || !state.parameters["Arg1"].empty()) {
                    result.stage_states.emplace_back(std::move(state));
                    state_rows.push_back(row);
                }
            }

            if (type != "Selection") {
                FlushChoiceBlock(pending_choice, result);
            }

            if (type == "Character") {
                current_speaker = ReadCharacterName(cmd_item);
                AddItemScore(result.show_character, current_speaker, 2.0f);
                continue;
            }

            if (type == "CharacterOff") {
                current_speaker.clear();
                continue;
            }

            if (type == "Text") {
                TextItem item;
                OrderKey order = {result.label_index, page_no, i, 0};

                TextStatus status = ReadTranslatableText(cmd_item, raw_column, result, order, protect_index, current_speaker, item, page_data);
                if (status == TextStatus::header_unavailable) {
                    return result;
                }
                if (status != TextStatus::ok) {
                    continue;
                }

                item.order = order;
                if(row) row_text[row].push_back(order);
                item.speaker = current_speaker;
                AddItemScore(result.speaker_character, current_speaker, 10.0f);
                
                result.scene_items.emplace_back(std::move(item));
                ++result.stats.text;
                continue;
            }

            if (type == "Selection") {
                TextItem option;
                OrderKey order = {result.label_index, page_no, i, static_cast<int>(ChoiceOptionCount(pending_choice))};

                TextStatus status = ReadTranslatableText(cmd_item, raw_column, result, order, protect_index, current_speaker, option, page_data);
                if (status == TextStatus::header_unavailable) {
                    return result;
                }
                if (status != TextStatus::ok) {
                    continue;
                }

                if (pending_choice.branches.empty()) {
                    pending_choice.order = {result.label_index, page_no, i, 0};
                }

                if(row) row_text[row].push_back(order);
                option.order = std::move(order);
                option.speaker = "mc";

                std::string target_label = ReadSelectionJumpLabel(cmd_item);
                auto branch_it = std::find_if(
                    pending_choice.branches.begin(),
                    pending_choice.branches.end(),
                    [&](const ChoiceBranch& branch) {
                        return branch.target_label == target_label;
                    });

                if (branch_it == pending_choice.branches.end()) {
                    ChoiceBranch branch;
                    branch.target_label = std::move(target_label);
                    branch.options.emplace_back(std::move(option));
                    pending_choice.branches.emplace_back(std::move(branch));
                } else {
                    branch_it->options.emplace_back(std::move(option));
                }

                ++result.stats.selection;
                continue;
            }

            if (type == "Jump" || type == "JumpRandom" || type == "JumpSubroutine") {
                std::string target = ReadJumpLabel(cmd_item);
                if (!target.empty()) {
                    OrderedJump jump;
                    jump.page_index = result.page_index;
                    jump.order = {result.label_index, page_no, i, 0};
                    jump.command_type = type;
                    jump.target_label = target;
                    jump.condition = jump_condition;

                    if (jump.command_type == "Jump" && !jump.condition.empty()) {
                        IfBlock if_block;
                        if_block.order = jump.order;
                        if_block.condition = jump.condition;
                        if_block.target_label = jump.target_label;
                        result.scene_items.emplace_back(std::move(if_block));
                    }

                    result.jumps.emplace_back(std::move(jump));

                    ++result.stats.jump;
                }
                continue;
            }
        }

        FlushChoiceBlock(pending_choice, result);

        for(size_t i=0;i<state_rows.size();++i)
            result.stage_states[i].text_orders=row_text[state_rows[i]];
        result.ok = true;
        return result;
    }


private:
    const RuntimeScenario& scenario_;
    const bool page_rec_;
    const bool retain_official_;
    // PageRec processes its ordered pages on the lookup thread. The alternate
    // JP text and tag numbering live only for this parse.
    const bool collect_original_;
    const bool collect_flow_;
    std::shared_ptr<ContinuationOriginalRows> originals_;
    ContinuationTextByOrder original_texts_;
    std::vector<ProtectedToken> original_protect_;
    int original_protect_index_ = 0;
    bool raw_was_replaced_ = false;
    bool different_projection_rows_ = false;
    bool header_logged_ = false; // Owned only by the ordered job submitter.
    int language_mask_ = 0; // PageRec parses synchronously on the hook thread.
    bool page_rec_targets_valid_ = true; // Same hook-thread ownership.

    std::atomic<int> abort_reason_{
        static_cast<int>(AbortReason::none)
    };

    BlockingQueue<PageParseJob> job_queue_;
    BlockingQueue<PageParseResult> result_queue_;
    std::vector<std::thread> workers_;

    QuestPtrSet target_map_;
    std::mutex target_map_mutex_;
    ScenarioParseResult result_;
    ParseStats total_stats_;
};

static ScenarioParseOutput ParseScenarioToResult(const RuntimeScenario& scenario) {
    const bool enabled = het::continuation::CaptureEnabled();
    ScenarioParseRunner runner(scenario, false, enabled);
    auto output = runner.Run();
    if (enabled && output.status == ScenarioParseStatus::ok && !output.target_map.empty()) {
        auto hash = HashContinuationSource(EncodeContinuationSource(output.result));
        output.result.continuation_source = {hash, hash};
    }
    return output;
}

} // namespace

int FindStoryTextColumn(void* command) {
    int column = -1;
    return FindStoryColumn(command, "Text", &column) ? column : -1;
}

bool ParsePageRecScene(void* scenario_data, void* data_manager, const std::string& entry_label,
                      Scene* scene, std::vector<std::string>* labels,
                      bool* has_complete_target_official_translation,
                      QuestTargetSet* target_set) {
    RuntimeScenario scenario;
    if (!ParseScenarioLabels(scenario_data, entry_label, &scenario)) return false;
    BuildLabelOrder(&scenario);
    const bool continuation = g_runtime_config.enable_page_rec_tasks && het::continuation::CaptureEnabled();
    ScenarioParseRunner runner(scenario, true, continuation);
    auto output = runner.Run();
    if (output.status != ScenarioParseStatus::ok) return false;
    CompleteStage(output.result.stage,data_manager);
    if (continuation && !output.target_map.empty()) {
        output.result.continuation_source = runner.PageRecSource(output.result);
        if (!output.result.continuation_source.original_hash.empty())
            PublishContinuationSource(scenario_data, output.result, output.target_map);
    }
    *scene = BuildSceneDocument(std::move(output.result));
    scene->raw_lang = runner.RawLanguage();
    *labels = scenario.label_order;
    *has_complete_target_official_translation = output.has_complete_official_translation;
    target_set->scenario_data_ptr = scenario_data;
    target_set->target_map = std::move(output.target_map);
    return true;
}

bool CatchScenario(
    void* scenario_data,
    const std::string& entry_label,
    het::scene_sync::SceneProductionLease production_lease,
    std::uint64_t captured_epoch,
    const std::string& quest_label, void* data_manager) {
    uintptr_t scenario_key = reinterpret_cast<uintptr_t>(scenario_data);

    QuestTargetSet target_set;
    target_set.scenario_data_ptr = scenario_data;

    RuntimeScenario scenario;
    if (!ParseScenarioLabels(scenario_data, entry_label, &scenario)) {
        LOGE("[ScenarioCatcher] failed to parse labels entry=%s data=%p",
             entry_label.c_str(),
             scenario_data);
        ForgetCaughtScenario(scenario_key, captured_epoch);
        return false;
    }

    BuildLabelOrder(&scenario);
    if (!BackfillSceneQuestLabel(scenario.result.scene, quest_label, captured_epoch)) {
        ForgetCaughtScenario(scenario_key, captured_epoch);
        return false;
    }
    LOGI("[ScenarioCatcher] scenario=%s entry=%s labels=%zu order=%zu",
         scenario.result.scene.c_str(),
         scenario.result.entry_label.c_str(),
         scenario.labels.size(),
         scenario.label_order.size());

    ScenarioParseOutput output = ParseScenarioToResult(scenario);
    output.result.quest_label = quest_label;
    // Failed and skipped parses have no write-back targets.
    if (output.status == ScenarioParseStatus::skipped_official_translation) {
        LOGI("[ScenarioCatcher] scenario skipped because official translation is complete entry=%s",
             entry_label.c_str());
        return true;
    }

    if (output.status != ScenarioParseStatus::ok) {
        LOGE("[ScenarioCatcher] failed to parse scene entry=%s", entry_label.c_str());
        ForgetCaughtScenario(scenario_key, captured_epoch);
        return false;
    }

    CompleteStage(output.result.stage,data_manager);
    PublishContinuationSource(scenario_data,output.result,output.target_map);
    if (production_lease.allowed() && !BackfillCapturedStage(output.result, captured_epoch)) return false;
    if (output.has_complete_official_translation) {
        if (!production_lease.allowed()) return false;
        if (GetSceneFileStatus(output.result.scene) != SceneFileStatus::not_found) return true;
        auto document = std::make_shared<const Scene>(BuildSceneDocument(std::move(output.result)));
        return SubmitContinuationSourceScene(std::move(document), std::move(production_lease), captured_epoch);
    }
    target_set.target_map = std::move(output.target_map);
    
    std::string scene_name = scenario.result.scene;

    if (!SubmitQuestTargetSet(scene_name, target_set)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> transition_lock(capture_transition_mutex);
        std::lock_guard<std::mutex> lock(caught_mutex);
        if (stop_reason.load(std::memory_order_acquire)
                == StopReason::user_pause
            || capture_pause_epoch.load(std::memory_order_acquire)
                != captured_epoch) {
            return true;
        }
        if (!caught_scenarios.emplace(scenario_key, captured_epoch).second) {
            LOGW("[ScenarioCatcher] scenario already caught entry=%s data=%p",
                 entry_label.c_str(),
                 scenario_data);
            return true;
        }
    }

    {
        std::lock_guard<std::mutex> transition_lock(capture_transition_mutex);
        if (stop_reason.load(std::memory_order_acquire)
                == StopReason::user_pause
            || capture_pause_epoch.load(std::memory_order_acquire)
                != captured_epoch) {
            return true;
        }
    }
    StartSceneBuilder();

    switch (GetSceneFileStatus(scene_name)) {
        case SceneFileStatus::complete: {
            if (!production_lease.allowed()) {
                ReportSceneProductionRejected(
                    scene_name,
                    production_lease.reason());
                LOGI(
                    "[FindScenarioData] complete Scene write-back rejected scene=%s reason=%d",
                    scene_name.c_str(),
                    static_cast<int>(production_lease.reason()));
                return false;
            }
            if (!SubmitSceneToWriter(scene_name, g_runtime_config.target_lang)) {
                LOGE("[FindScenarioData] failed to rewrite scene to quest entry=%s", entry_label.c_str());
                return false;
            }
            LOGI("[FindScenarioData] scene file already complete, skipping scene=%s", scene_name.c_str());
            return true;
        }
        case SceneFileStatus::pending:
            if (!SubmitExistingScene(scene_name, captured_epoch)) {
                LOGE("[FindScenarioData] failed to post existing scene to api scene=%s", scene_name.c_str());
                return false;
            }
            return true;
        case SceneFileStatus::not_found:
            SubmitScenarioParseResult(
                std::move(output.result),
                std::move(production_lease),
                captured_epoch);
            return true;
    }

    return true;
}
