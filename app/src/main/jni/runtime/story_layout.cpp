#include "runtime/story_layout.hpp"
#include "runtime/runtime_snapshot.hpp"
#include "runtime/utage_runtime.hpp"
#include <algorithm>
#include <cmath>

namespace het::story_layout {
namespace {
using namespace het::utage;
struct Vec2 { float x, y; };
struct Type {
    int font;
    float letters, spacing;
};

const StoryLayoutMethods& Methods() { return runtime::Snapshot().story_layout; }

void* Get(void* receiver, const void* method, void** args = nullptr) {
    if (!receiver) return nullptr;
    void* exception = nullptr;
    void* result = api.runtime_invoke(method, receiver, args, &exception);
    return exception ? nullptr : result;
}

template<class T> bool Read(void* boxed, T& value) {
    if (!boxed) return false;
    value = *static_cast<T*>(api.object_unbox(boxed));
    return true;
}

template<class T> bool Set(void* receiver, const char* name, T value) {
    void* args[] = {&value};
    return api.Call(receiver, name, 1, args);
}

struct Window {
    Root text, generator, rect, face;
    Vec2 size{}, faceMin{}, faceMax{}, facePosition{};
    Type original{}, current{};
    bool resized = false, movedFace = false;

    bool SetType(Type next) {
        if (next.letters != current.letters) {
            void* args[] = {&next.letters};
            if (!api.Invoke(Methods().set_letters, generator.Get(), args)) return false;
            current.letters = next.letters;
        }
        if (next.spacing != current.spacing) {
            if (!Set(text.Get(), "set_lineSpacing", next.spacing)) return false;
            current.spacing = next.spacing;
        }
        if (next.font != current.font) {
            if (!Set(text.Get(), "set_fontSize", next.font)) return false;
            current.font = next.font;
        }
        return true;
    }

    bool Restore() {
        bool ok = SetType(original);
        if (resized) {
            if (Set(rect.Get(), "set_sizeDelta", size)) resized = false;
            else ok = false;
        }
        return ok;
    }

    void Release() {
        if (!Restore()) LOGW("[StoryLayout] could not restore dialogue");
        if (movedFace) {
            Set(face.Get(), "set_anchorMin", faceMin);
            Set(face.Get(), "set_anchorMax", faceMax);
            Set(face.Get(), "set_anchoredPosition", facePosition);
        }
        *this = Window{};
    }

    // The native face is optional and normally hidden. Preserve both its bounds and active state.
    bool AnchorFace() {
        if (movedFace) return true;
        void* found = nullptr;
        void* args[] = {api.string_new("RootChildren/FaceIcon")};
        if (!api.Call(rect.Get(), "Find", 1, args, &found)) return false;
        if (!found) return true;
        face = Root(found);
        float parentHeight;
        if (!face.Get() || !Read(api.Get(found, "get_anchorMin"), faceMin)
            || !Read(api.Get(found, "get_anchorMax"), faceMax)
            || !Read(api.Get(found, "get_anchoredPosition"), facePosition)
            || !Read(api.Get(api.Get(api.Get(found, "get_parent"), "get_rect"), "get_height"), parentHeight))
            return false;
        if (faceMin.y != faceMax.y || faceMin.y == 1) return true;
        movedFace = true;
        return Set(found, "set_anchorMax", Vec2{faceMax.x, 1})
            && Set(found, "set_anchorMin", Vec2{faceMin.x, 1})
            && Set(found, "set_anchoredPosition", Vec2{facePosition.x, facePosition.y - (1 - faceMin.y) * parentHeight});
    }

    bool Begin(void* target, void* transform) {
        if (target != text.Get() || transform != rect.Get()) {
            Release();
            text = Root(target);
            generator = Root(Get(target, Methods().generator));
            rect = Root(transform);
        }
        if (!text.Get() || !generator.Get() || !rect.Get() || !Restore()) return false;
        Type base{};
        if (!Read(api.Get(transform, "get_sizeDelta"), size)
            || !Read(api.Get(target, "get_fontSize"), base.font) || base.font <= 0
            || !Read(api.Get(target, "get_lineSpacing"), base.spacing)
            || !Read(Get(generator.Get(), Methods().letters), base.letters)) return false;
        current = original = base;
        return true;
    }
};

Window normal, theater;

struct Metrics {
    bool over = false, ruby = false;
    int count = 0;
    float required = 0;
};

bool Measure(Window& w, Metrics& out) {
    // Utage's PreferredHeight excludes overflowing lines. Refresh the full string without
    // touching LengthOfView, then inspect the same per-line flags used by the renderer.
    const auto& m = Methods();
    if (!api.Invoke(m.refresh, w.generator.Get(), nullptr)) return false;
    Root lines(Get(w.generator.Get(), m.lines));
    out = {};
    out.count = api.Int(lines.Get(), "get_Count");
    if (out.count < 0) return false;
    float y = 0;
    for (int i = 0; i < out.count; ++i) {
        void* args[] = {&i};
        void* line = nullptr;
        bool over;
        float height;
        int font;
        if (!api.Call(lines.Get(), "get_Item", 1, args, &line)
            || !Read(Get(line, m.over), over) || !Read(Get(line, m.height), height)
            || !Read(Get(line, m.max_font), font)) return false;
        out.over |= over;
        if (!out.ruby) out.ruby = api.Int(Get(line, m.ruby), "get_Count", 0) > 0;
        // The last line needs its glyph height, without the gap to the following line.
        out.required = std::max(out.required, y + font);
        y += height;
    }
    return true;
}

bool Resize(Window& w, Metrics& metrics, const StoryLayoutConfig& cfg) {
    if (cfg.auto_adjust_height && !metrics.over) return true;
    int lineHeight;
    void* args[] = {&w.original.font};
    if (!Read(Get(w.text.Get(), Methods().line_height, args), lineHeight) || lineHeight <= 0) return false;
    int extra = cfg.fixed_extra_lines;
    if (cfg.auto_adjust_height) {
        float available;
        void* rect = api.Get(w.text.Get(), "get_rectTransform");
        if (!Read(api.Get(api.Get(rect, "get_rect"), "get_height"), available) || available <= 0) return false;
        extra = std::clamp(static_cast<int>(std::ceil((metrics.required - available) / lineHeight)),
                           1, cfg.max_extra_lines);
    }
    if (!w.AnchorFace()) return false;
    do {
        if (!Set(w.rect.Get(), "set_sizeDelta", Vec2{w.size.x, w.size.y + lineHeight * extra})) return false;
        w.resized = true;
        if (!Measure(w, metrics)) return false;
    } while (metrics.over && cfg.auto_adjust_height && ++extra <= cfg.max_extra_lines);
    LOGI("[StoryLayout] height lines=%d extra=%d lineHeight=%d over=%d",
         metrics.count, std::min(extra, cfg.auto_adjust_height ? cfg.max_extra_lines : cfg.fixed_extra_lines),
         lineHeight, metrics.over);
    return true;
}

bool FitType(Window& w, Metrics& metrics, const StoryLayoutConfig& cfg) {
    const Type base = w.original;
    const int minFont = (base.font * cfg.min_font_size_percent + 99) / 100;
    const int steps = std::max(5, base.font - minFont);
    float ruby = 0;
    if (metrics.ruby && !Read(Get(w.generator.Get(), Methods().ruby_scale), ruby)) return false;
    const float minSpacing = std::min(base.spacing, std::max(1.0f + ruby, base.spacing - 0.25f));
    for (int i = 1; metrics.over && i <= steps; ++i) {
        const float progress = static_cast<float>(i) / steps;
        Type next = base;
        next.font -= static_cast<int>(std::round((base.font - minFont) * progress));
        if (cfg.reduce_letter_spacing && base.letters > 0)
            next.letters = base.letters * (1.0f - 0.5f * progress);
        if (cfg.reduce_line_spacing) next.spacing -= (base.spacing - minSpacing) * progress;
        if (next.font == w.current.font && next.spacing == w.current.spacing && next.letters == w.current.letters)
            continue;
        if (!w.SetType(next) || !Measure(w, metrics)) return false;
    }
    LOGI("[StoryLayout] type lines=%d font=%d letters=%.2f spacing=%.2f over=%d",
         metrics.count, w.current.font, w.current.letters, w.current.spacing, metrics.over);
    return true;
}
} // namespace

void OnTextChanged(void* messageWindow) {
    void* transform = api.Get(messageWindow, "get_transform");
    const std::string name = api.Text(api.Get(transform, "get_name"));
    if (name != "MessageWindow" && name != "MessageWindow_theater") return;
    Window& w = name == "MessageWindow" ? normal : theater;
    void* text = Get(messageWindow, Methods().text);
    if (!text || !w.Begin(text, transform)) {
        w.Release();
        LOGW("[StoryLayout] could not bind %s", name.c_str());
        return;
    }
    void* content = api.Get(text, "get_text");
    if (!content || !api.string_length(content)) return;
    const auto& cfg = g_runtime_config.story_layout;
    Metrics metrics;
    if (!Measure(w, metrics)) {
        LOGW("[StoryLayout] no line data for %s", name.c_str());
        return;
    }
    LOGI("[StoryLayout] %s lines=%d required=%.1f font=%d over=%d", name.c_str(),
         metrics.count, metrics.required, w.original.font, metrics.over);
    if (cfg.auto_adjust_height && cfg.adjust_window_height && !metrics.over) return;
    if (!cfg.adjust_window_height && !metrics.over) return;
    const bool ok = cfg.adjust_window_height ? Resize(w, metrics, cfg) : FitType(w, metrics, cfg);
    if (!ok) {
        w.Release();
        LOGW("[StoryLayout] could not adjust %s", name.c_str());
    } else if (metrics.over) {
        LOGW("[StoryLayout] overflow at configured limit in %s", name.c_str());
    }
}

void EndSession() {
    normal.Release();
    theater.Release();
}
} // namespace het::story_layout
