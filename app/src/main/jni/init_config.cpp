#include "housamo.hpp"
#include <inttypes.h>

RuntimeConfig g_runtime_config;

bool make_runtime_config(
    const CharacterWeightConfig& character_weight,
    int scene_worker_count,
    const std::string& target_lang,
    bool enable_page_rec_debug,
    bool enable_page_rec_tasks,
    bool enable_ruby_translation,
    bool parse_only_debug,
    bool show_story_auto_button,
    bool show_story_text_mode_button,
    float story_auto_speed,
    const StoryLayoutConfig& story_layout,
    bool overwrite_existing,
    const std::string& base_dir,
    RuntimeConfig* out) {
    if (out == nullptr) {
        LOGE("make_runtime_config failed: out is nullptr");
        return false;
    }

    if (scene_worker_count < 1 || scene_worker_count > 4) {
        LOGE("make_runtime_config failed: scene_worker_count=%d is outside 1..4",
             scene_worker_count);
        return false;
    }
    if (target_lang.empty()) {
        LOGE("make_runtime_config failed: target_lang is empty");
        return false;
    } else if (target_lang != "en" && target_lang != "zh-tw" && target_lang != "zh-cn") {
        LOGW("unsupported target_lang=%s, might couldnt work properly", target_lang.c_str());
    }

    out->character_weight = character_weight;
    out->scene_worker_count = scene_worker_count;
    out->target_lang = target_lang;
    out->enable_page_rec_debug = enable_page_rec_debug;
    out->enable_page_rec_tasks = enable_page_rec_tasks;
    out->enable_ruby_translation = enable_ruby_translation;
    out->parse_only_debug = parse_only_debug;
    out->show_story_auto_button = show_story_auto_button;
    out->show_story_text_mode_button = show_story_text_mode_button;
    out->story_auto_speed = story_auto_speed;
    out->story_layout = story_layout;
    out->overwrite_existing = overwrite_existing;
    out->base_dir = base_dir;
    LOGI("character weight config: high_relevance=%.3f mid_relevance=%.3f density_high=%.3f"
         " text_low_score=%.3f text_mentioned_score=%.3f related_num=%d low_term_score=%d"
         " scene_worker_count=%d target_lang=%s"
         " parse_only_debug=%d overwrite_existing=%d base_dir=%s",
         out->character_weight.high_relevance,
         out->character_weight.mid_relevance,
         out->character_weight.density_high,
         out->character_weight.text_low_score,
         out->character_weight.text_mentioned_score,
         out->character_weight.related_num,
         out->character_weight.low_term_score,
         out->scene_worker_count,
         out->target_lang.c_str(),
         out->parse_only_debug ? 1 : 0,
         out->overwrite_existing ? 1 : 0,
         out->base_dir.c_str());
    return true;
}
