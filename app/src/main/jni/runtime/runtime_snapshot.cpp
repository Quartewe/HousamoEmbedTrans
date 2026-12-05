#include "runtime/runtime_snapshot.hpp"
#include "runtime/runtime_abi.hpp"
#include "runtime/utage_runtime.hpp"
#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <map>
#include <set>

namespace het::runtime {
namespace {
struct Metadata {
    void* handle = nullptr;
    void* (*domain_get)() = nullptr;
    const void** (*domain_get_assemblies)(void*, size_t*) = nullptr;
    void* (*assembly_get_image)(const void*) = nullptr;
    void* (*class_from_name)(void*, const char*, const char*) = nullptr;
    const char* (*class_get_name)(void*) = nullptr;
    const char* (*class_get_namespace)(void*) = nullptr;
    void* (*class_get_declaring_type)(void*) = nullptr;
    void* (*class_get_nested_types)(void*, void**) = nullptr;
    const void* (*class_get_methods)(void*, void**) = nullptr;
    void* (*class_get_fields)(void*, void**) = nullptr;
    void* (*class_from_type)(const void*) = nullptr;
    void* (*class_get_element_class)(void*) = nullptr;
    int32_t (*class_array_element_size)(void*) = nullptr;
    int32_t (*class_instance_size)(void*) = nullptr;
    int32_t (*class_value_size)(void*, uint32_t*) = nullptr;
    bool (*class_is_valuetype)(void*) = nullptr;
    bool (*class_is_enum)(void*) = nullptr;
    bool (*class_is_inflated)(void*) = nullptr;
    bool (*class_has_references)(void*) = nullptr;
    const char* (*method_get_name)(const void*) = nullptr;
    uint32_t (*method_get_param_count)(const void*) = nullptr;
    const void* (*method_get_param)(const void*, uint32_t) = nullptr;
    const void* (*method_get_return_type)(const void*) = nullptr;
    void* (*method_get_class)(const void*) = nullptr;
    uint32_t (*method_get_flags)(const void*, uint32_t*) = nullptr;
    bool (*method_is_generic)(const void*) = nullptr;
    bool (*method_is_inflated)(const void*) = nullptr;
    const char* (*field_get_name)(void*) = nullptr;
    size_t (*field_get_offset)(void*) = nullptr;
    const void* (*field_get_type)(void*) = nullptr;
    int (*field_get_flags)(void*) = nullptr;
    void (*field_static_get_value)(void*, void*) = nullptr;
    char* (*type_get_name)(const void*) = nullptr;
    void (*free)(void*) = nullptr;
    int32_t (*string_length)(void*) = nullptr;
    const char16_t* (*string_chars)(void*) = nullptr;
    uint32_t (*array_length)(void*) = nullptr;
    uint32_t (*array_object_header_size)() = nullptr;
    void* (*object_get_virtual_method)(void*, const void*) = nullptr;
    void* (*object_get_class)(void*) = nullptr;
    ~Metadata() { if (handle) shadowhook_dlclose(handle); }
    bool Load(const LoadedImage& image, std::string& error) {
        handle = shadowhook_dlopen("libil2cpp.so");
        if (!handle) { error = "metadata: libil2cpp.so handle unavailable"; return false; }
#define GET(name) \
        name = reinterpret_cast<decltype(name)>(shadowhook_dlsym(handle, "il2cpp_" #name)); \
        if (!name || !image.Executable(reinterpret_cast<uintptr_t>(name))) { \
            error = "missing executable export: il2cpp_" #name; return false; }
        GET(domain_get); GET(domain_get_assemblies); GET(assembly_get_image);
        GET(class_from_name); GET(class_get_name); GET(class_get_namespace); GET(class_get_declaring_type);
        GET(class_get_nested_types); GET(class_get_methods); GET(class_get_fields); GET(class_from_type);
        GET(class_get_element_class); GET(class_array_element_size); GET(class_instance_size); GET(class_value_size);
        GET(class_is_valuetype); GET(class_is_enum); GET(class_is_inflated); GET(class_has_references);
        GET(method_get_name); GET(method_get_param_count); GET(method_get_param); GET(method_get_return_type);
        GET(method_get_class); GET(method_get_flags); GET(method_is_generic); GET(method_is_inflated);
        GET(field_get_name); GET(field_get_offset); GET(field_get_type); GET(field_get_flags); GET(field_static_get_value);
        GET(type_get_name); GET(free); GET(string_length); GET(string_chars); GET(array_length);
        GET(array_object_header_size); GET(object_get_virtual_method); GET(object_get_class);
#undef GET
        return true;
    }
    std::string TypeName(const void* type) {
        if (!type) return {};
        char* name = type_get_name(type);
        std::string result = name ? name : "";
        if (name) free(name);
        // IL metadata spelling may include a generic arity marker. Compare
        // the complete constructed type, keeping every generic argument.
        for (size_t pos = 0; (pos = result.find('`', pos)) != std::string::npos;) {
            size_t end = pos + 1;
            while (end < result.size() && result[end] >= '0' && result[end] <= '9') ++end;
            if (end > pos + 1 && end < result.size() && result[end] == '<') result.erase(pos, end - pos);
            else ++pos;
        }
        for (size_t pos = 0; (pos = result.find(", ", pos)) != std::string::npos;) result.erase(pos + 1, 1);
        return result;
    }
};

struct Builder {
    Metadata api;
    const LoadedImage& image;
    size_t pointer_offset;
    std::string& error;
    RuntimeSnapshot result;
    size_t object_size = 0;
    struct ListType { void* klass; std::string element_type; };
    std::vector<ListType> lists;
    std::map<uintptr_t, const void*> entries;
    bool Fail(const std::string& item) { if (error.empty()) error = item; return false; }
    bool Identity(void* cls, const char* ns, const char* name) {
        return cls && std::strcmp(api.class_get_name(cls), name) == 0
            && std::strcmp(api.class_get_namespace(cls), ns) == 0;
    }
    void* Class(const char* ns, const char* name) {
        void* found = nullptr;
        size_t count = 0;
        void* domain = api.domain_get();
        if (!domain) { Fail("il2cpp_domain_get returned null"); return nullptr; }
        const void** assemblies = api.domain_get_assemblies(domain, &count);
        if (!assemblies || !count) { Fail("IL2CPP assemblies unavailable"); return nullptr; }
        for (size_t i = 0; i < count; ++i) {
            void* cls = api.class_from_name(api.assembly_get_image(assemblies[i]), ns, name);
            if (!cls) continue;
            if (!Identity(cls, ns, name) || api.class_get_declaring_type(cls)) continue;
            if (found && found != cls) { Fail(std::string("ambiguous class: ") + ns + "." + name); return nullptr; }
            found = cls;
        }
        if (!found) Fail(std::string("missing class: ") + ns + "." + name);
        // A metadata layout query prepares IL2CPP's native class layout and
        // vtable. It does not run managed .cctor (runtime_class_init does).
        if (found) api.class_has_references(found);
        return found;
    }
    void* Nested(void* outer, const char* name, bool coroutine = false) {
        if (!outer) return nullptr;
        void* iter = nullptr; void* found = nullptr;
        while (void* cls = api.class_get_nested_types(outer, &iter)) {
            const char* actual = api.class_get_name(cls);
            bool match = std::strcmp(actual, name) == 0;
            if (coroutine) {
                const size_t n = std::strlen(name);
                const char* suffix = actual + std::min(n, std::strlen(actual));
                match = std::strncmp(actual, name, n) == 0 && *suffix
                    && std::all_of(suffix, suffix + std::strlen(suffix), [](char c) { return c >= '0' && c <= '9'; });
            }
            if (!match || api.class_get_declaring_type(cls) != outer
                || std::strcmp(api.class_get_namespace(cls), "") != 0) continue;
            if (found) { Fail(std::string("ambiguous nested class: ") + api.class_get_name(outer) + "/" + name); return nullptr; }
            found = cls;
        }
        if (!found) Fail(std::string("missing nested class: ") + api.class_get_name(outer) + "/" + name);
        if (found) api.class_has_references(found);
        return found;
    }
    const void* Method(void* cls, const char* name, std::initializer_list<const char*> parameters,
                       uintptr_t& address, const char* return_type, bool is_static = false) {
        if (!cls) return nullptr;
        const void* found = nullptr; void* iter = nullptr;
        while (const void* m = api.class_get_methods(cls, &iter)) {
            if (api.method_get_class(m) != cls || std::strcmp(api.method_get_name(m), name) != 0
                || api.method_get_param_count(m) != parameters.size()) continue;
            bool match = true; size_t i = 0;
            for (const char* expected : parameters)
                if (api.TypeName(api.method_get_param(m, i++)) != expected) match = false;
            if (!match) continue;
            if (found) { Fail(std::string("ambiguous method: ") + api.class_get_name(cls) + "." + name); return nullptr; }
            found = m;
        }
        const std::string label = std::string(api.class_get_name(cls)) + "." + name;
        if (!found) { Fail("missing exact method: " + label); return nullptr; }
        if (api.method_is_generic(found) || api.method_is_inflated(found)) {
            Fail("generic method entry unsupported: " + label); return nullptr;
        }
        uint32_t impl_flags = 0;
        if ((!is_static && api.class_is_valuetype(cls))
            || ((api.method_get_flags(found, &impl_flags) & 0x10) != 0) != is_static
            || api.TypeName(api.method_get_return_type(found)) != return_type) {
            Fail("method receiver/return signature changed: " + label); return nullptr;
        }
        if (std::strcmp(return_type, "System.Void") != 0 && std::strcmp(return_type, "System.Boolean") != 0) {
            void* returned = api.class_from_type(api.method_get_return_type(found));
            if (!returned || api.class_is_valuetype(returned)) {
                Fail("method reference return ABI changed: " + label); return nullptr;
            }
        }
        if (!ReadMetadata(reinterpret_cast<uintptr_t>(found) + pointer_offset, &address, sizeof(address))
            || !address || !image.Executable(address) || (address & 3)) {
            Fail("invalid executable method entry: " + label); return nullptr;
        }
        auto inserted = entries.emplace(address, found);
        if (!inserted.second && inserted.first->second != found) {
            Fail("method entry shared by distinct metadata methods: " + label); return nullptr;
        }
        LOGI("[RuntimeSnapshot] method %s=%p", label.c_str(), reinterpret_cast<void*>(address));
        return found;
    }
    void* Field(void* cls, const char* name, const char* alternate = nullptr) {
        if (!cls) return nullptr;
        void* found = nullptr; void* iter = nullptr;
        while (void* f = api.class_get_fields(cls, &iter)) {
            if (std::strcmp(api.field_get_name(f), name) != 0
                && (!alternate || std::strcmp(api.field_get_name(f), alternate) != 0)) continue;
            if (found) { Fail(std::string("ambiguous field: ") + name); return nullptr; }
            found = f;
        }
        if (!found) Fail(std::string("missing declared field: ") + api.class_get_name(cls) + "." + name);
        return found;
    }
    void* Offset(void* cls, const char* name, size_t& offset, const char* expected = nullptr,
                 const char* alternate = nullptr) {
        void* f = Field(cls, name, alternate); if (!f) return nullptr;
        const auto type = api.field_get_type(f);
        const auto type_name = api.TypeName(type);
        if (expected && type_name != expected) { Fail(std::string("field type changed: ") + name + " = " + type_name); return nullptr; }
        void* fc = api.class_from_type(type);
        const size_t width = type_name == "System.Boolean" ? 1 :
            type_name == "System.Int32" || type_name == "System.UInt32" ? 4 : sizeof(void*);
        offset = api.field_get_offset(f);
        const int32_t size = api.class_instance_size(cls);
        if (!fc || (api.field_get_flags(f) & 0x10) || size <= 0 || offset < object_size
            || offset > static_cast<size_t>(size) || width > static_cast<size_t>(size) - offset
            || (expected == nullptr && api.class_is_valuetype(fc))) {
            Fail(std::string("invalid instance field layout: ") + api.class_get_name(cls) + "." + name); return nullptr;
        }
        if (Identity(fc, "System.Collections.Generic", "List`1")) {
            const std::string prefix = "System.Collections.Generic.List<";
            if (type_name.compare(0, prefix.size(), prefix) != 0 || type_name.back() != '>') {
                Fail("invalid closed List type: " + type_name); return nullptr;
            }
            lists.push_back({fc, type_name.substr(prefix.size(), type_name.size() - prefix.size() - 1)});
        }
        LOGI("[RuntimeSnapshot] field %s.%s=%zu", api.class_get_name(cls), name, offset);
        return f;
    }
    bool Fields() {
        auto& l = result.layout;
#define F(cls, name, slot, type) if (!Offset(Class("Utage", cls), name, l.slot, type)) return false
        F("AdvPage", "<CurrentData>k__BackingField", adv_page.current_data, "Utage.AdvScenarioPageData");
        F("AdvPage", "engine", adv_page.engine, "Utage.AdvEngine");
        F("AdvEngine", "selectionManager", adv_engine.selection_manager, "Utage.AdvSelectionManager");
        F("AdvSelectionManager", "selections", adv_selection_manager.selections, "System.Collections.Generic.List<Utage.AdvSelection>");
        F("AdvSelectionManager", "<IsShowing>k__BackingField", adv_selection_manager.is_showing, "System.Boolean");
        F("AdvSelection", "text", adv_selection.text, "System.String");
        F("AdvSelection", "row", adv_selection.row_data, "Utage.StringGridRow");
        F("AdvUguiSelection", "text", adv_ugui_selection.text, "UnityEngine.UI.Text");
        F("AdvUguiSelection", "data", adv_ugui_selection.data, "Utage.AdvSelection");
        F("AdvScenarioPageData", "<CommandList>k__BackingField", adv_scenario_page_data.command_list, "System.Collections.Generic.List<Utage.AdvCommand>");
        F("AdvScenarioPageData", "<TextDataList>k__BackingField", adv_scenario_page_data.text_data_list, "System.Collections.Generic.List<Utage.AdvCommandText>");
        F("AdvScenarioPageData", "<ScenarioLabelData>k__BackingField", adv_scenario_page_data.scenario_label_data, "Utage.AdvScenarioLabelData");
        F("AdvScenarioPageData", "<PageNo>k__BackingField", adv_scenario_page_data.page_no, "System.Int32");
        F("AdvScenarioPageData", "<MessageWindowName>k__BackingField", adv_scenario_page_data.message_window_name, "System.String");
        F("AdvScenarioLabelData", "<PageDataList>k__BackingField", scenario_label_data.page_data_list, "System.Collections.Generic.List<Utage.AdvScenarioPageData>");
        F("AdvScenarioLabelData", "<ScenarioLabel>k__BackingField", scenario_label_data.scenario_label, "System.String");
        F("AdvScenarioLabelData", "<Next>k__BackingField", scenario_label_data.next, "Utage.AdvScenarioLabelData");
        F("AdvScenarioLabelData", "<CommandList>k__BackingField", scenario_label_data.command_list, "System.Collections.Generic.List<Utage.AdvCommand>");
        F("AdvScenarioLabelData", "scenarioLabelCommand", scenario_label_data.scenario_label_command, "Utage.AdvCommandScenarioLabel");
        F("AdvScenarioData", "name", adv_scenario_data.name, "System.String");
        F("AdvScenarioData", "jumpDataList", adv_scenario_data.jump_data_list, "System.Collections.Generic.List<Utage.AdvScenarioJumpData>");
        F("AdvScenarioData", "scenarioLabels", adv_scenario_data.scenario_labels, "System.Collections.Generic.Dictionary<System.String,Utage.AdvScenarioLabelData>");
        F("AdvCommand", "<RowData>k__BackingField", adv_command.row_data, "Utage.StringGridRow");
        F("AdvCommand", "<Id>k__BackingField", adv_command.type, "System.String");
        F("StringGridRow", "rowIndex", string_grid_row.row_index, "System.Int32");
        F("StringGridRow", "strings", string_grid_row.strings, "System.String[]");
        F("AdvCommandCharacter", "characterInfo", adv_command_character.character_info, "Utage.AdvCharacterInfo");
        F("AdvCharacterInfo", "<NameText>k__BackingField", adv_command_character.name_text, "System.String");
        F("AdvCommandSelection", "jumpLabel", adv_command_selection.jump_label, "System.String");
        F("AdvCommandJump", "jumpLabel", adv_command_jump.jump_label, "System.String");
#undef F
        return true;
    }
    bool Containers() {
        auto& l = result.layout;
        void* object = Class("System", "Object"); if (!object) return false;
        const int ref_size = api.class_array_element_size(object);
        l.il2cpp_array.first_element = api.array_object_header_size();
        l.il2cpp_array.pointer_size = ref_size;
        if (ref_size != sizeof(void*) || l.il2cpp_array.first_element < object_size
            || l.il2cpp_array.first_element % alignof(void*) != 0) return Fail("invalid IL2CPP reference-array layout");
        if (lists.empty()) return Fail("closed business List types missing");
        bool first = true;
        for (const auto& list : lists) {
            void* cls = list.klass;
            if (!api.class_is_inflated(cls)) return Fail("business List is not a closed generic");
            api.class_has_references(cls);
            size_t items = 0, count = 0;
            const std::string array_type = list.element_type + "[]";
            void* field = Offset(cls, "_items", items, array_type.c_str());
            if (!field || !Offset(cls, "_size", count, "System.Int32")) return false;
            void* element = api.class_get_element_class(api.class_from_type(api.field_get_type(field)));
            const auto separator = list.element_type.rfind('.');
            if (separator == std::string::npos) return Fail("business List element has no namespace");
            void* expected_element = Class(list.element_type.substr(0, separator).c_str(),
                                           list.element_type.substr(separator + 1).c_str());
            if (!element || !expected_element || element != expected_element
                || api.class_is_valuetype(element) || api.class_array_element_size(element) != ref_size)
                return Fail("List backing array element differs from its closed type: " + list.element_type);
            if (first) { l.il2cpp_list.items = items; l.il2cpp_list.size = count; first = false; }
            else if (items != l.il2cpp_list.items || count != l.il2cpp_list.size)
                return Fail("closed business List layouts differ");
        }
        void* df = Field(Class("Utage", "AdvScenarioData"), "scenarioLabels"); if (!df) return false;
        void* dict = api.class_from_type(api.field_get_type(df));
        if (!Identity(dict, "System.Collections.Generic", "Dictionary`2") || !api.class_is_inflated(dict))
            return Fail("scenarioLabels is not a closed Dictionary");
        api.class_has_references(dict);
        void* ef = Offset(dict, "_entries", l.il2cpp_dictionary.entries, nullptr, "entries");
        if (!ef || !Offset(dict, "_count", l.il2cpp_dictionary.count, "System.Int32", "count")) return false;
        void* entry = api.class_get_element_class(api.class_from_type(api.field_get_type(ef)));
        if (!entry || !api.class_is_valuetype(entry) || !api.class_is_inflated(entry))
            return Fail("Dictionary Entry[] is not a closed value-type array");
        api.class_has_references(entry);
        const int stride = api.class_array_element_size(entry);
        uint32_t alignment = 0;
        const int value_size = api.class_value_size(entry, &alignment);
        if (stride <= 0 || value_size != stride || !alignment || stride % alignment
            || api.class_instance_size(entry) != stride + object_size)
            return Fail("Dictionary Entry value/array/boxed sizes disagree");
        l.dictionary_entry.size = stride;
        const struct { const char* name; const char* type; size_t* target; size_t width; } fields[] = {
            {"hashCode", "System.Int32", &l.dictionary_entry.hash_code, sizeof(int32_t)},
            {"key", "System.String", &l.dictionary_entry.key, sizeof(void*)},
            {"value", "Utage.AdvScenarioLabelData", &l.dictionary_entry.value, sizeof(void*)}};
        for (const auto& f : fields) {
            if (!Offset(entry, f.name, *f.target, f.type)) return false;
            *f.target -= object_size;
            if (*f.target > l.dictionary_entry.size || f.width > l.dictionary_entry.size - *f.target)
                return Fail(std::string("Dictionary Entry element field outside stride: ") + f.name);
        }
        for (size_t i = 0; i < 3; ++i)
            for (size_t j = i + 1; j < 3; ++j)
                if (*fields[i].target < *fields[j].target + fields[j].width
                    && *fields[j].target < *fields[i].target + fields[i].width)
                    return Fail("Dictionary Entry fields overlap");
        return true;
    }
    bool LahLabelInfo() {
        void* cls = Class("Lifewonders.LAH.Adv", "AdvLabelInfo");
        if (!cls || !api.class_is_valuetype(cls) || api.class_is_enum(cls) || api.class_is_inflated(cls))
            return Fail("LAH AdvLabelInfo is not the expected non-generic value type");
        auto& l = result.layout.lah_label_info;
        uint32_t alignment = 0;
        const int size = api.class_value_size(cls, &alignment);
        // AAPCS64 B.4: a non-homogeneous composite larger than 16 bytes is
        // replaced by a pointer to the caller's copy. These are ABI limits,
        // not an archived AdvLabelInfo size or field offset.
        if (size <= 16 || alignment != alignof(uintptr_t) || size % alignment
            || api.class_instance_size(cls) != size + object_size)
            return Fail("LAH AdvLabelInfo does not support ARM64 indirect argument passing");
        l.size = static_cast<size_t>(size);
        size_t translated = 0;
        const struct { const char* name; const char* type; size_t* offset; size_t width; } fields[] = {
            {"LabelName", "System.String", &l.label_name, sizeof(void*)},
            {"ChapterName", "System.String", &l.chapter_name, sizeof(void*)},
            {"BookName", "System.String", &l.book_name, sizeof(void*)},
            {"SheetName", "System.String", &l.sheet_name, sizeof(void*)},
            {"IsTranslated", "System.Boolean", &translated, sizeof(bool)}};
        size_t count = 0; void* iter = nullptr;
        while (void* f = api.class_get_fields(cls, &iter)) {
            if (!(api.field_get_flags(f) & 0x10)) ++count;
        }
        if (count != std::size(fields)) return Fail("LAH AdvLabelInfo instance field set changed");
        std::vector<std::pair<size_t, size_t>> spans;
        size_t extent = 0;
        for (const auto& f : fields) {
            if (!Offset(cls, f.name, *f.offset, f.type)) return false;
            *f.offset -= object_size;
            if (*f.offset > l.size || f.width > l.size - *f.offset || *f.offset % f.width)
                return Fail(std::string("LAH AdvLabelInfo argument field layout changed: ") + f.name);
            spans.emplace_back(*f.offset, *f.offset + f.width);
            extent = std::max(extent, *f.offset + f.width);
        }
        std::sort(spans.begin(), spans.end());
        for (size_t i = 1; i < spans.size(); ++i)
            if (spans[i - 1].second > spans[i].first) return Fail("LAH AdvLabelInfo fields overlap");
        if ((extent + alignment - 1) / alignment * alignment != l.size)
            return Fail("LAH AdvLabelInfo value size exceeds its declared fields and alignment");
        LOGI("[RuntimeSnapshot] LAH AdvLabelInfo size=%zu alignment=%u fields=%zu/%zu/%zu/%zu/%zu",
             l.size, alignment, l.label_name, l.chapter_name, l.book_name, l.sheet_name, translated);
        return true;
    }
    bool Build() {
        if (!api.Load(image, error)) return false;
        void* object = Class("System", "Object"); if (!object) return false;
        const int size = api.class_instance_size(object);
        if (size <= 0) return Fail("System.Object instance size unavailable");
        object_size = static_cast<size_t>(size);
        result.string_length = api.string_length; result.string_chars = api.string_chars;
        result.array_length = api.array_length;
        uintptr_t execute = 0;
        if (!Method(Class("UnityEngine", "UnitySynchronizationContext"), "ExecuteTasks", {}, execute, "System.Void", true)) return false;
        auto& m = result.methods; auto& c = result.choice_back; auto& t = c.continuation;
#define M(ns, cls, method, slot, ret, ...) if (!Method(Class(ns, cls), method, {__VA_ARGS__}, slot, ret)) return false
        M("Utage", "AdvDataManager", "FindScenarioData", m.find_scenario_data, "Utage.AdvScenarioData", "System.String");
        M("Utage", "AdvCommand", "InitFromPageData", m.init_base, "System.Void", "Utage.AdvScenarioPageData");
        M("Utage", "AdvCommandText", "InitFromPageData", m.init_text, "System.Void", "Utage.AdvScenarioPageData");
        const void* add = Method(Class("Utage", "AdvChapterData"), "AddScenario",
            {"System.Collections.Generic.Dictionary<System.String,Utage.AdvScenarioData>",
             "Lifewonders.LAH.Adv.AdvLabelInfo"}, m.chapter_add_scenario, "System.Void");
        uint32_t add_impl_flags = 0;
        if (!add || (api.method_get_flags(add, &add_impl_flags) & 0x10)
            || api.TypeName(api.method_get_return_type(add)) != "System.Void"
            || api.class_from_type(api.method_get_param(add, 1)) != Class("Lifewonders.LAH.Adv", "AdvLabelInfo"))
            return Fail("LAH AdvChapterData.AddScenario instance signature changed");
        M("Utage", "AdvMessageWindow", "PageTextChange", m.page_text_change, "System.Void", "Utage.AdvPage");
        M("Utage", "AdvSelectionManager", "Show", m.show_selection, "System.Void");
        t.show = m.show_selection;
        M("Utage", "AdvPage", "RemakeText", m.remake_text, "System.Void");
        M("Utage", "AdvUguiSelection", "Init", m.ugui_selection_init, "System.Void", "Utage.AdvSelection", "System.Action<Utage.AdvUguiSelection>");
        M("Utage", "AdvUguiSelectionManager", "ClearAll", m.ugui_selection_clear_all, "System.Void");
        M("UnityEngine.UI", "Text", "set_text", m.ui_text_set_text, "System.Void", "System.String");
        M("UnityEngine.UI", "Text", "set_font", m.ui_text_set_font, "System.Void", "UnityEngine.Font");
        M("Utage", "AdvPage", "BeginPage", c.begin_page, "System.Void", "Utage.AdvScenarioPageData");
        void* save_class = Class("Utage", "AdvSaveManager");
        const void* save = Method(save_class, "UpdateAutoSaveData", {"Utage.AdvEngine"}, c.save_page, "System.Void");
        if (!save) return false;
        uint32_t impl_flags = 0;
        if ((api.method_get_flags(save, &impl_flags) & 0x60) != 0x40)
            return Fail("AdvSaveManager.UpdateAutoSaveData is not a non-final virtual method");
        M("Utage", "AdvSelectionManager", "TryStartWaitInputIfShowing", c.wait_input, "System.Boolean");
        M("Utage", "AdvSelectionManager", "Select", c.select, "System.Void", "Utage.AdvSelection");
        M("Utage", "AdvScenarioPlayer", "StartScenario", c.start_scenario, "System.Void", "System.String", "System.Int32");
        M("Utage", "AdvScenarioPlayer", "EndScenario", c.end_scenario, "System.Void");
        M("Utage", "AdvEngine", "OnDestroy", c.destroy, "System.Void");
        M("Utage", "AdvEngine", "LoadSaveData", c.load, "System.Void", "Utage.AdvSaveData");
        if (!Method(Nested(Class("Utage", "AdvEngine"), "<CoStartSaveData>d__", true), "MoveNext", {}, c.move_load, "System.Boolean")) return false;
        M("Utage", "AdvEngine", "CoStartSaveData", c.create_load, "System.Collections.IEnumerator", "Utage.AdvSaveData");
        M("Utage", "AdvEngine", "CoStartGameSub", c.start_game, "System.Collections.IEnumerator", "System.String");
        M("Utage", "AdvUguiSelectionManager", "OnTap", t.tap, "System.Void", "Utage.AdvUguiSelection");
        M("Utage", "AdvPage", "UpdatePageTextData", t.text, "System.Void", "Utage.AdvCommandText");
        M("Utage", "AdvReadHistorySaveData", "AddReadPage", t.add_read, "System.Void", "System.String", "System.Int32");
        M("Utage", "AdvSelectedHistorySaveData", "AddData", t.add_history, "System.Void", "Utage.AdvSelection");
        M("Utage", "AdvCommandCharacter", "DoCommand", t.character, "System.Void", "Utage.AdvEngine");
        M("Utage", "AdvCommandCharacterOff", "DoCommand", t.character_off, "System.Void", "Utage.AdvEngine");
        M("Utage", "AdvCommandBg", "DoCommand", t.background, "System.Void", "Utage.AdvEngine");
        M("Utage", "AdvCommandBgOffBase", "DoCommand", t.background_off, "System.Void", "Utage.AdvEngine");
        M("Utage", "AdvCommand", "IsLoadEnd", t.load_end, "System.Boolean");
        if (!Method(Nested(Class("Utage", "AdvScenarioThread"), "<CoStartPage>d__", true), "MoveNext", {}, t.move_page, "System.Boolean")) return false;
        uintptr_t enable_save = 0, system_data = 0, save_manager = 0;
        M("Utage", "AdvScenarioThread", "EnableSaveOnPageTop", enable_save, "System.Boolean");
        M("Utage", "AdvScenarioThread", "CheckSystemDataWriteIfChanged", system_data, "System.Void");
        const void* get_save = Method(Class("Utage", "AdvEngine"), "get_SaveManager", {}, save_manager, "Utage.AdvSaveManager");
        if (!get_save || api.class_from_type(api.method_get_return_type(get_save)) != save_class)
            return Fail("AdvEngine.get_SaveManager return type changed");
#undef M
        if (!Fields() || !Containers() || !LahLabelInfo()) return false;
        void* status = Nested(Class("Utage", "AdvPage"), "PageStatus");
        if (!status || !api.class_is_enum(status)) return Fail("AdvPage.PageStatus enum missing");
        void* underlying = Field(status, "value__");
        if (!underlying || api.TypeName(api.field_get_type(underlying)) != "System.Int32")
            return Fail("AdvPage.PageStatus underlying type changed");
        const struct { const char* name; int32_t* value; } values[] = {
            {"SendChar", &c.send_char}, {"WaitEffectOnInputInPage", &c.wait_effect_on_input_in_page},
            {"WaitInputInPage", &c.wait_input_in_page}, {"WaitInputBrPage", &c.wait_input_br_page}};
        std::set<int32_t> distinct;
        for (const auto& value : values) {
            void* f = Field(status, value.name);
            if (!f || (api.field_get_flags(f) & 0x50) != 0x50
                || api.class_from_type(api.field_get_type(f)) != status) return Fail("PageStatus literal changed");
            api.field_static_get_value(f, value.value);
            if (!distinct.insert(*value.value).second) return Fail("PageStatus values are not distinct");
            LOGI("[RuntimeSnapshot] PageStatus.%s=%d", value.name, *value.value);
        }
        uint32_t vptr = 0, vinfo = 0;
        if (!ResolveSaveVtableOffsets(image, reinterpret_cast<uintptr_t>(api.object_get_virtual_method),
            reinterpret_cast<uintptr_t>(api.object_get_class), save, save_class, c.save_page, vptr, vinfo, error)) return false;
        EhFrameFunctionBounds bounds;
        if (!image.Bounds(t.move_page, bounds, error)) return false;
        SavePageCallerScanInput input;
        input.instructions = reinterpret_cast<const uint32_t*>(bounds.start);
        input.instruction_count = (bounds.end - bounds.start) / sizeof(uint32_t);
        input.function_start = bounds.start; input.enable_save_on_page_top = enable_save;
        input.check_system_data_write = system_data; input.update_auto_save_data = c.save_page;
        input.command_is_load_end = t.load_end; input.get_save_manager = save_manager;
        input.ranges = image.readonly.data(); input.range_count = image.readonly.size();
        input.vtable_method_ptr_offset = vptr; input.vtable_method_info_offset = vinfo;
        const auto scan = ScanSavePageCaller(input);
        if (!scan.ok || !image.Executable(scan.save_page_caller)) return Fail("SavePageCaller: " + scan.error);
        c.save_page_caller = scan.save_page_caller;
        LOGI("[RuntimeSnapshot] SavePageCaller=%p vtable=%u/%u", reinterpret_cast<void*>(c.save_page_caller), vptr, vinfo);
        auto& business = het::utage::api;
        if (!business.Init()) return Fail("runtime IL2CPP exports: " + business.load_error);
#define CHECK(name) if (!business.name || !image.Executable(reinterpret_cast<uintptr_t>(business.name))) \
            return Fail("missing executable business export: il2cpp_" #name)
        CHECK(domain_get); CHECK(domain_get_assemblies); CHECK(assembly_get_image); CHECK(class_from_name);
        CHECK(class_get_parent); CHECK(class_get_method_from_name); CHECK(class_get_methods);
        CHECK(method_get_name); CHECK(method_get_param_count); CHECK(method_get_param); CHECK(class_from_type);
        CHECK(class_get_field_from_name); CHECK(object_get_class); CHECK(class_is_valuetype);
        CHECK(object_unbox); CHECK(object_new); CHECK(runtime_invoke); CHECK(field_get_value_object);
        CHECK(field_get_value); CHECK(field_set_value); CHECK(field_set_value_object); CHECK(field_static_get_value);
        CHECK(string_new); CHECK(gchandle_new); CHECK(gchandle_get_target); CHECK(gchandle_free);
        CHECK(string_length); CHECK(string_chars); CHECK(array_new); CHECK(gc_wbarrier_set_field);
        CHECK(gchandle_new_weakref); CHECK(string_new_len);
#undef CHECK
        return true;
    }
};
} // namespace
std::unique_ptr<const RuntimeSnapshot> BuildSnapshot(const LoadedImage& image, size_t offset, std::string& error) {
    Builder builder{{}, image, offset, error};
    if (!builder.Build()) return nullptr;
    return std::make_unique<const RuntimeSnapshot>(std::move(builder.result));
}
} // namespace het::runtime
