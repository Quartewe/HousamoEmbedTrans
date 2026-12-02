#include "runtime/lah_font.hpp"
#include "runtime/utage_runtime.hpp"
#include <chrono>

namespace {
using namespace het::utage;
Root chineseFonts[2];
std::chrono::steady_clock::time_point nextSearch{};
bool reportedMissingFont = false;
using SetFont = void (*)(void*, void*, const void*);
SetFont rawSetFont = nullptr;
void* fontHook = nullptr;
std::vector<std::uint32_t> textTargets;

void* TargetFont() {
    const auto& language = g_runtime_config.target_lang;
    return language == "zh-cn" ? chineseFonts[0].Get()
         : language == "zh-tw" ? chineseFonts[1].Get() : nullptr;
}

void HookSetFont(void* text, void* font, const void* method) {
    for (auto it = textTargets.begin(); it != textTargets.end();) {
        void* target = api.gchandle_get_target(*it);
        if (!target) {
            api.gchandle_free(*it);
            it = textTargets.erase(it);
            continue;
        }
        ++it;
        if (target != text) continue;
        void* wanted = TargetFont();
        if (wanted && font != wanted) {
            font = wanted;
            LOGI("[LahFont] keep %s on %s", api.Text(api.Get(text, "get_name")).c_str(),
                 api.Text(api.Get(font, "get_name")).c_str());
        }
        break;
    }
    rawSetFont(text, font, method);
}

bool RegisterText(void* text) {
    if (!api.gchandle_new_weakref) return false;
    if (!fontHook) {
        const void* setter = api.Method(api.Class("UnityEngine.UI", "Text"), "set_font", 1);
        if (!setter) return false;
        // MethodInfo starts with methodPointer in this supported IL2CPP build.
        void* address = *static_cast<void* const*>(setter);
        fontHook = shadowhook_hook_func_addr(address, reinterpret_cast<void*>(HookSetFont),
                                            reinterpret_cast<void**>(&rawSetFont));
        if (!fontHook) {
            LOGW("[LahFont] Text.set_font hook failed: %d", shadowhook_get_errno());
            return false;
        }
    }
    for (auto handle : textTargets) {
        if (api.gchandle_get_target(handle) == text) return true;
    }
    textTargets.push_back(api.gchandle_new_weakref(text, false));
    return true;
}

void FindChineseFonts() {
    // Reuse the game's fonts without changing its localization setting.
    void* args[] = {api.string_new("UnityEngine.Font, UnityEngine.TextRenderingModule")};
    const void* getType = api.Overload(api.Class("System", "Type"), "GetType", 1, 0,
                                     api.Class("System", "String"));
    void* exception = nullptr;
    Root type(getType ? api.runtime_invoke(getType, nullptr, args, &exception) : nullptr);
    if (exception || !type.Get()) {
        LOGW("[LahFont] Unity font type unavailable");
        return;
    }
    const void* find = api.Method(api.Class("UnityEngine", "Resources"),
                                  "FindObjectsOfTypeAll", 1);
    void* findArgs[] = {type.Get()};
    Root fonts(find ? api.runtime_invoke(find, nullptr, findArgs, &exception) : nullptr);
    if (exception || !fonts.Get()) return;
    const auto& layout = g_runtime_config.layout.il2cpp_array;
    const int count = read_int(fonts.Get(), layout.length);
    for (int i = 0; i < count; ++i) {
        void* font = read_ptr(fonts.Get(), layout.first_element + i * layout.pointer_size);
        const std::string name = api.Text(api.Get(font, "get_name"));
        const int index = name == "NotoSansSC-Bold" ? 0 : name == "NotoSansCJKtc-Bold" ? 1 : -1;
        if (index >= 0) chineseFonts[index] = Root(font);
    }
    if (!chineseFonts[0].Get() && !chineseFonts[1].Get() && !reportedMissingFont) {
        LOGW("[LahFont] Chinese font unavailable: loadedFonts=%d", count);
        reportedMissingFont = true;
    }
}

void Apply(void* text) {
    if (!text) return;
    // Match the translation slot, including Japanese game UI with Chinese
    // translations. The game's menu language does not select that slot.
    const auto& language = g_runtime_config.target_lang;
    if (language != "zh-cn" && language != "zh-tw") return;
    const int index = language == "zh-cn" ? 0 : 1;
    if (!chineseFonts[index].Get() && std::chrono::steady_clock::now() >= nextSearch) {
        nextSearch = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        FindChineseFonts();
    }
    void* font = chineseFonts[index].Get();
    if (!font || !RegisterText(text) || api.Get(text, "get_font") == font) return;
    void* args[] = {font};
    if (api.Call(text, "set_font", 1, args)) {
        LOGI("[LahFont] %s -> %s", api.Text(api.Get(text, "get_name")).c_str(),
             api.Text(api.Get(font, "get_name")).c_str());
    }
}
} // namespace

void ApplyLahMessageFont(void* window) {
    if (!window || !api.Init()) return;
    void* ui = api.Get(window, "get_MessageWindow");
    void* text = api.Get(ui, "get_Text");
    if (!text) {
        static bool reported = false;
        if (!reported) LOGW("[LahFont] story text component unavailable: window=%p ui=%p", window, ui);
        reported = true;
        return;
    }
    Apply(text);
    void* name = nullptr;
    api.Read(ui, "nameText", name);
    Apply(name);
}

void ApplyLahSelectionFont(void* selection) {
    if (!selection || !api.Init()) return;
    void* text = nullptr;
    api.Read(selection, "text", text);
    Apply(text);
}
