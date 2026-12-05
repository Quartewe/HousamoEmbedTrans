#include "runtime/continuation_sheet.hpp"
#include "rapidjson/stringbuffer.h"
#include "rapidjson/writer.h"

namespace het::continuation {
using namespace utage;
namespace {
enum Column { Command, Arg1, Arg2, Arg3, Arg4, Arg5, Arg6, Text, Columns };
using Row = std::array<std::string, Columns>;
using Rows = std::vector<Row>;

std::string Cell(const rapidjson::Value& value, const char* key) {
    auto it = value.FindMember(key);
    if (it == value.MemberEnd())
        return {};
    if (it->value.IsString())
        return {it->value.GetString(), it->value.GetStringLength()};
    if (!it->value.IsNumber())
        return {};
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    it->value.Accept(writer);
    return {buffer.GetString(), buffer.GetSize()};
}

// Every step gets its own label. Branch leaves jump to the next enclosing
// step, including empty options. The only handoff to original content is at end.
struct Block {
    const rapidjson::Value* list;
    std::string path, entry, after;
};
void WaitFade(Rows& rows) {
    rows.push_back({"WaitFadeObjects", "AllCharacterLayers"});
    rows.push_back({"WaitFadeObjects", "AllBgLayers"});
}
void Compile(const rapidjson::Value& steps, const std::string& prefix, Sheet& out, Rows& rows) {
    size_t sequence = 0;
    auto label = [&]() { return prefix + "_" + std::to_string(++sequence); };
    std::string end = label();
    out.entry = label();
    std::vector<Block> pending{{&steps, "/steps", out.entry, end}};
    while (!pending.empty()) {
        Block block = std::move(pending.back());
        pending.pop_back();
        std::string here = block.entry;
        if (block.list->Empty()) {
            rows.push_back({"*" + here});
            rows.push_back({"Jump", "*" + block.after});
        }
        for (rapidjson::SizeType i = 0; i < block.list->Size(); ++i) {
            const auto& step = (*block.list)[i];
            const std::string next = i + 1 == block.list->Size() ? block.after : label();
            const std::string path = block.path + "/" + std::to_string(i);
            rows.push_back({"*" + here});
            auto& metadata = out.steps[here];
            metadata.path = path;
            std::string type = Cell(step, "type");
            if (type == "dialogue") {
                metadata.speaker = Cell(step, "speaker");
                rows.push_back({"Text", "", "", "", "", "", "", Cell(step, "text")});
            } else if (type == "choice") {
                metadata.choice = true;
                const auto& options = step["options"];
                for (rapidjson::SizeType j = 0; j < options.Size(); ++j) {
                    const auto& option = options[j];
                    const std::string branch = label();
                    std::string optionPath = path + "/options/" + std::to_string(j);
                    metadata.optionPaths[branch] = optionPath;
                    rows.push_back({"Selection", "*" + branch, "", "", "", "", "", Cell(option, "text")});
                    pending.push_back({&option["steps"], optionPath + "/steps", branch, next});
                }
                // Utage inserts SelectionEnd when the next command is a different type.
            } else {
                std::string action = Cell(step, "action"), fade = Cell(step, "fade");
                if (action == "bg")
                    rows.push_back({"Bg", Cell(step, "bg"), "", "", "", "", fade});
                else if (action == "character")
                    rows.push_back({"Character", Cell(step, "character"), Cell(step, "pattern"),
                                    Cell(step, "layer"), Cell(step, "x"), Cell(step, "y"), fade});
                else if (action == "character_off") {
                    auto target = Cell(step, "target");
                    rows.push_back({"CharacterOff", target == "all" ? "" : target, "", "", "", "", fade});
                } else
                    WaitFade(rows);
            }
            rows.push_back({"Jump", "*" + next});
            here = next;
        }
    }
    rows.push_back({"*" + end});
    WaitFade(rows);
    if (!out.merge.empty())
        rows.push_back({"Jump", "*" + out.merge});
}
} // namespace

bool BuildSheet(void* manager, const rapidjson::Value& steps, const std::string& prefix, Sheet& out) {
    Root settings(api.Get(manager, "get_SettingDataManager")), macros(api.Get(manager, "get_MacroManager"));
    out.table = Root(api.Get(manager, "get_ScenarioDataTbl"));
    out.key = Root(api.string_new(prefix.c_str()));
    Root grid = NewObject("Utage", "StringGrid"), sheet = NewObject("Utage", "AdvImportScenarioSheet");
    out.scenario = NewObject("Utage", "AdvScenarioData");
    void* str = api.Class("System", "String");
    if (!str || !out.table.Get() || !settings.Get() || !macros.Get() || !grid.Get() || !sheet.Get() ||
        !out.scenario.Get())
        return false;
    int csv = 0;
    void* args[] = {out.key.Get(), out.key.Get(), &csv};
    auto klass = api.object_get_class(grid.Get());
    if (!api.Invoke(api.Overload(klass, ".ctor", 3, 1, str), grid.Get(), args))
        return false;
    Rows rows{{"Command", "Arg1", "Arg2", "Arg3", "Arg4", "Arg5", "Arg6", "Text"}};
    Compile(steps, prefix, out, rows);
    const void* addRow = nullptr;
    for (auto& row : rows) {
        Root array(api.array_new(str, Columns));
        if (!array.Get())
            return false;
        if (!addRow)
            addRow = api.Overload(klass, "AddRow", 1, 0, api.object_get_class(array.Get()));
        auto slots = reinterpret_cast<void**>(static_cast<unsigned char*>(array.Get()) +
                                              het::runtime::Snapshot().layout.il2cpp_array.first_element);
        for (size_t i = 0; i < row.size(); ++i) {
            // Macro/entity import examines every cell. Give it a neutral
            // text cell and install the authored dialogue on the imported row.
            bool literal = i == Text && (row[Command] == "Text" || row[Command] == "Selection");
            const std::string& value = row[i];
            void* cell = literal ? api.string_new("text")
                                 : api.string_new_len(value.data(), static_cast<uint32_t>(value.size()));
            if (!cell)
                return false;
            api.gc_wbarrier_set_field(array.Get(), slots + i, cell);
        }
        void* rowArgs[] = {array.Get()};
        if (!api.Invoke(addRow, grid.Get(), rowArgs))
            return false;
    }
    int first = 0;
    void* headerArgs[] = {&first};
    void* importArgs[] = {grid.Get(), settings.Get(), macros.Get()};
    void *ctorArgs[] = {sheet.Get()}, *initArgs[] = {settings.Get()};
    if (!api.Call(grid.Get(), "ParseHeader", 1, headerArgs) || !api.Call(sheet.Get(), ".ctor", 3, importArgs))
        return false;
    Root imported(api.Get(sheet.Get(), "get_Rows"));
    if (api.Int(imported.Get(), "get_Count") != static_cast<int>(rows.size()))
        return false;
    for (size_t index = 1; index < rows.size(); ++index) {
        if (rows[index][Command] != "Text" && rows[index][Command] != "Selection")
            continue;
        int at = static_cast<int>(index);
        void* getArgs[] = {&at};
        void* row = nullptr;
        if (!api.Call(imported.Get(), "get_Item", 1, getArgs, &row))
            return false;
        void* array = api.Get(row, "get_Strings");
        if (!array || api.Int(row, "get_Length") <= Text)
            return false;
        const auto& text = rows[index][Text];
        Root value(api.string_new_len(text.data(), static_cast<uint32_t>(text.size())));
        if (!value.Get())
            return false;
        auto slots = reinterpret_cast<void**>(static_cast<unsigned char*>(array) +
                                              het::runtime::Snapshot().layout.il2cpp_array.first_element);
        api.gc_wbarrier_set_field(array, slots + Text, value.Get());
    }
    if (!api.Call(out.scenario.Get(), ".ctor", 1, ctorArgs) ||
        !api.Call(out.scenario.Get(), "Init", 1, initArgs))
        return false;
    Root entry(api.string_new(out.entry.c_str()));
    void* entryArgs[] = {entry.Get()};
    void* found = nullptr;
    if (!api.Call(out.scenario.Get(), "FindScenarioLabelData", 1, entryArgs, &found) || !found)
        return false;
    void* registerArgs[] = {out.key.Get(), out.scenario.Get()};
    return api.Call(out.table.Get(), "Add", 2, registerArgs);
}

void UnregisterSheet(Sheet& sheet) {
    void* args[] = {sheet.key.Get()};
    api.Call(sheet.table.Get(), "Remove", 1, args);
}
} // namespace het::continuation
