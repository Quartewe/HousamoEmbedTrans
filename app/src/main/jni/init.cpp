#include <fstream>
#include <thread>
#include <chrono>
#include <jni.h>
#include <inttypes.h>
#include "housamo.hpp"
#include "bridge/jni_bridge.hpp"
#include "translation/pipeline/translation_pipeline_internal.hpp"

JavaBridge g_java_bridge;

static jfieldID get_field_id(JNIEnv* env, jobject obj, const char* name, const char* signature) {
    if (obj == nullptr) {
        LOGE("get_field_id failed: object is nullptr for field %s", name);
        return nullptr;
    }

    jclass cls = env->GetObjectClass(obj);
    if (cls == nullptr) {
        LOGE("get_field_id failed: class is nullptr for field %s", name);
        return nullptr;
    }

    jfieldID field_id = env->GetFieldID(cls, name, signature);
    env->DeleteLocalRef(cls);

    if (field_id == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        LOGE("get_field_id failed: %s %s", name, signature);
    }

    return field_id;
}

static int get_int_field(JNIEnv* env, jobject obj, const char* name) {
    jfieldID field_id = get_field_id(env, obj, name, "I");
    if (field_id == nullptr) {
        return 0;
    }

    return env->GetIntField(obj, field_id);
}

static float get_float_field(JNIEnv* env, jobject obj, const char* name) {
    jfieldID field_id = get_field_id(env, obj, name, "F");
    if (field_id == nullptr) {
        return 0.0f;
    }

    return env->GetFloatField(obj, field_id);
}

static CharacterWeightConfig jcls_to_character_weight_config(
    JNIEnv* env,
    jobject characterWeightObj) {
    CharacterWeightConfig out;
    out.high_relevance = get_float_field(env, characterWeightObj, "highRelevance");
    out.mid_relevance = get_float_field(env, characterWeightObj, "midRelevance");
    out.density_high = get_float_field(env, characterWeightObj, "densityHigh");
    out.text_low_score = get_float_field(env, characterWeightObj, "textLowScore");
    out.text_mentioned_score = get_float_field(env, characterWeightObj, "textMentionedScore");
    out.related_num = get_int_field(env, characterWeightObj, "relatedNum");
    out.low_term_score = get_int_field(env, characterWeightObj, "lowTermScore");
    return out;
}

static std::string jstring_to_string(JNIEnv* env, jstring value) {
    if (value == nullptr) {
        return {};
    }

    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) {
        return {};
    }

    std::string out(chars);
    env->ReleaseStringUTFChars(value, chars);
    return out;
}

namespace {
jclass initialization_class = nullptr;
jmethodID initialization_callback = nullptr;
std::atomic<bool> initialization_started{false};
std::once_flag initialization_reported;
std::atomic<bool> initialization_result_ready{false};
std::atomic<bool> initialization_result_consumed{false};
std::atomic<bool> initialization_delivery_active{false};
bool initialization_success = false;
std::string initialization_error;
}

void het::runtime::ReportInitializationResult(bool success, const std::string& error) {
    std::call_once(initialization_reported, [&] {
        initialization_success = success;
        initialization_error = error;
        initialization_result_ready.store(true, std::memory_order_release);
        LOGI("[RuntimeSnapshot] final success=%d detail=%s", success ? 1 : 0, error.c_str());
    });
    RetryInitializationResult();
}

void het::runtime::RetryInitializationResult() {
    if (!initialization_result_ready.load(std::memory_order_acquire)
        || initialization_result_consumed.load(std::memory_order_acquire)) return;
    if (initialization_delivery_active.exchange(true, std::memory_order_acq_rel)) return;
    struct DeliveryScope {
        ~DeliveryScope() { initialization_delivery_active.store(false, std::memory_order_release); }
    } scope;
    JNIEnv* env = nullptr;
    bool attached = false;
    const auto status = g_java_bridge.jvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
    if (status != JNI_OK) {
        if (status != JNI_EDETACHED || g_java_bridge.jvm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
            LOGE("[RuntimeSnapshot] final result retained: could not attach report thread");
            return;
        }
        attached = true;
    }
    // Do not clear an exception owned by an existing Java caller.
    if (env->ExceptionCheck()) {
        if (attached) g_java_bridge.jvm->DetachCurrentThread();
        return;
    }
    jstring reason = env->NewStringUTF(initialization_error.c_str());
    jboolean consumed = JNI_FALSE;
    if (reason) {
        consumed = env->CallStaticBooleanMethod(initialization_class, initialization_callback,
                                               initialization_success ? JNI_TRUE : JNI_FALSE, reason);
        env->DeleteLocalRef(reason);
    }
    if (env->ExceptionCheck()) {
        env->ExceptionClear();
        LOGE("[RuntimeSnapshot] final result retained: Java delivery failed");
    } else if (consumed == JNI_TRUE) {
        initialization_result_consumed.store(true, std::memory_order_release);
    }
    if (attached) g_java_bridge.jvm->DetachCurrentThread();
}

bool InitJniBridge(JNIEnv* env, jclass main_hook_class) {
    if (!env || !main_hook_class) {
        LOGE("InitJniBridge failed: invalid argument");
        return false;
    }

    // 防止 nativeStart 意外重复调用时泄漏 GlobalRef
    if (g_java_bridge.main_hook_class != nullptr) {
        LOGW("JNI bridge already initialized");
        return true;
    }

    auto global_class = static_cast<jclass>(
        env->NewGlobalRef(main_hook_class)
    );

    if (!global_class) {
        LOGE("Failed to create MainHook global reference");
        return false;
    }

    jmethodID resolve_request_id_method = env->GetStaticMethodID(
        global_class,
        "resolveTranslationRequestId",
        "([B)[B"
    );

    if (!resolve_request_id_method) {
        LOGE(
            "MainHook.resolveTranslationRequestId(byte[]) not found"
        );

        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }

        env->DeleteGlobalRef(global_class);
        return false;
    }

    jmethodID submit_translation_method = env->GetStaticMethodID(
        global_class,
        "submitTranslation",
        "(Ljava/lang/String;[B)[B"
    );

    if (!submit_translation_method) {
        LOGE(
            "MainHook.submitTranslation(String, byte[]) not found"
        );

        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }

        env->DeleteGlobalRef(global_class);
        return false;
    }

    jmethodID report_scene_rejected_method = env->GetStaticMethodID(
        global_class,
        "reportSceneProductionRejected",
        "(Ljava/lang/String;I)V"
    );

    if (!report_scene_rejected_method) {
        LOGE(
            "MainHook.reportSceneProductionRejected(String, int) not found"
        );

        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }

        env->DeleteGlobalRef(global_class);
        return false;
    }

    jmethodID report_story_position_method = env->GetStaticMethodID(
        global_class, "reportStoryPosition", "(Ljava/lang/String;Ljava/lang/String;I)V");
    if (!report_story_position_method) {
        if (env->ExceptionCheck()) env->ExceptionClear();
        env->DeleteGlobalRef(global_class);
        LOGE("MainHook.reportStoryPosition not found");
        return false;
    }

    // 所有查找都成功后再发布，避免留下半初始化状态
    g_java_bridge.resolve_request_id_method = resolve_request_id_method;
    g_java_bridge.submit_translation_method = submit_translation_method;
    g_java_bridge.report_scene_rejected_method = report_scene_rejected_method;
    g_java_bridge.report_story_position_method = report_story_position_method;
    g_java_bridge.main_hook_class = global_class;
    LOGI("JNI bridge initialized");
    return true;
}

void ReportSceneProductionRejected(
    const std::string& scene_name,
    het::scene_sync::RejectReason reason
) {
    if ((reason != het::scene_sync::RejectReason::sync_worker_hold
            && reason != het::scene_sync::RejectReason::scene_blocked)
        || scene_name.empty()
        || !g_java_bridge.jvm
        || !g_java_bridge.main_hook_class
        || !g_java_bridge.report_scene_rejected_method) {
        return;
    }

    const int reason_code = static_cast<int>(reason);

    JNIEnv* env = nullptr;
    bool attached_here = false;
    const jint env_status = g_java_bridge.jvm->GetEnv(
        reinterpret_cast<void**>(&env),
        JNI_VERSION_1_6
    );
    if (env_status != JNI_OK) {
        if (env_status != JNI_EDETACHED
            || g_java_bridge.jvm->AttachCurrentThread(&env, nullptr)
                != JNI_OK) {
            LOGW(
                "[ScenePolicy] could not attach rejection-report thread scene=%s",
                scene_name.c_str()
            );
            return;
        }
        attached_here = true;
    }

    jstring scene = env->NewStringUTF(scene_name.c_str());
    if (scene == nullptr) {
        if (env->ExceptionCheck()) {
            env->ExceptionClear();
        }
        if (attached_here) {
            g_java_bridge.jvm->DetachCurrentThread();
        }
        return;
    }

    env->CallStaticVoidMethod(
        g_java_bridge.main_hook_class,
        g_java_bridge.report_scene_rejected_method,
        scene,
        static_cast<jint>(reason_code)
    );
    if (env->ExceptionCheck()) {
        LOGW(
            "[ScenePolicy] Java rejection report failed scene=%s",
            scene_name.c_str()
        );
        env->ExceptionClear();
    }
    env->DeleteLocalRef(scene);
    if (attached_here) {
        g_java_bridge.jvm->DetachCurrentThread();
    }
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeStart(
    JNIEnv* env,
    jclass clazz,
    jobject characterWeightObj,
    jint sceneWorkerCount,
    jboolean enablePageRecDebug,
    jboolean enablePageRecTasks,
    jboolean enableRubyTranslation,
    jboolean enableParseOnlyDebug,
    jboolean showStoryAutoButton,
    jboolean showStoryTextModeButton,
    jfloat storyAutoSpeed,
    jboolean adjustWindowHeight,
    jboolean autoAdjustHeight,
    jboolean allowLetterSpacingReduction,
    jboolean allowLineSpacingReduction,
    jint minFontSizePercent,
    jint maxExtraLines,
    jint fixedExtraLines,
    jboolean overwriteExistingJson,
    jstring targetLanguage,
    jstring chardictJson,
    jstring gametermsJson,
    jstring baseDir
) {
    if (initialization_started.exchange(true)) return;
    initialization_callback = env->GetStaticMethodID(clazz, "onNativeInitializationResult", "(ZLjava/lang/String;)Z");
    if (!initialization_callback) return; // Pending JNI exception reaches MainHook's startup catch.
    initialization_class = static_cast<jclass>(env->NewGlobalRef(clazz));
    if (!initialization_class) return;
    CharacterWeightConfig character_weight = jcls_to_character_weight_config(env, characterWeightObj);

    std::string target_lang = jstring_to_string(env, targetLanguage);
    std::string chardict_json = jstring_to_string(env, chardictJson);
    std::string gameterms_json = jstring_to_string(env, gametermsJson);
    std::string base_dir = jstring_to_string(env, baseDir);

    RuntimeConfig config;

    if(!InitJniBridge(env, clazz)) {
        // A pending synchronous exception belongs to MainHook's startup catch.
        if (env->ExceptionCheck()) return;
        het::runtime::ReportInitializationResult(false, "JNI bridge initialization failed");
        return;
    }

    if (!make_runtime_config(
            character_weight,
            static_cast<int>(sceneWorkerCount),
            target_lang,
            enablePageRecDebug == JNI_TRUE,
            enablePageRecTasks == JNI_TRUE,
            enableRubyTranslation == JNI_TRUE,
            enableParseOnlyDebug == JNI_TRUE,
            showStoryAutoButton == JNI_TRUE,
            showStoryTextModeButton == JNI_TRUE,
            storyAutoSpeed,
            StoryLayoutConfig{adjustWindowHeight == JNI_TRUE, autoAdjustHeight == JNI_TRUE,
                              allowLetterSpacingReduction == JNI_TRUE, allowLineSpacingReduction == JNI_TRUE,
                              minFontSizePercent, maxExtraLines, fixedExtraLines},
            overwriteExistingJson == JNI_TRUE,
            base_dir,
            &config)) {
        het::runtime::ReportInitializationResult(false, "invalid native user settings");
        return;
    }

    g_runtime_config = config;

    LOGI("Ruby translation enabled=%d (capture-time tag protection)",
         config.enable_ruby_translation ? 1 : 0);

    StartJsonManager(std::move(chardict_json), std::move(gameterms_json));
    std::thread(het::runtime::StartRuntime).detach();
}

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) { // JNI_OnLoad函数是JNI库被加载时调用的函数，返回JNI版本号
    g_java_bridge.jvm = vm;
    InitializeNativeLog(vm);
    LOGI("JNI_OnLoad called");
    // std::thread(InitThread).detach(); (已移交给Java层调用nativeStart函数来启动线程)
    return JNI_VERSION_1_6;
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeRetryInitializationResult(JNIEnv*, jclass) {
    het::runtime::RetryInitializationResult();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeBeginSceneSyncHold(
    JNIEnv*,
    jclass
) {
    return BeginSceneSyncHold() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeWaitForSceneProductionIdle(
    JNIEnv*,
    jclass
) {
    het::scene_sync::g_scene_production_policy.WaitForActiveZero();
    LOGI("[SceneSync] Scene/request preparation drained; snapshot may proceed");
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeBeginSceneSyncDrain(
    JNIEnv*,
    jclass
) {
    const bool accepted = BeginSceneSyncDrain();
    LOGI("[SceneSync] request preparation drain accepted=%d active=%d",
         accepted ? 1 : 0, het::scene_sync::g_scene_production_policy.ActiveCount());
    return accepted ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeReplaceBlockedScenes(
    JNIEnv* env,
    jclass,
    jobjectArray scene_names
) {
    if (env == nullptr || scene_names == nullptr) {
        ResetSceneProductionPolicy();
        return JNI_FALSE;
    }

    const jsize count = env->GetArrayLength(scene_names);
    if (count < 0 || count > 65536) {
        ResetSceneProductionPolicy();
        return JNI_FALSE;
    }

    std::vector<std::string> names;
    names.reserve(static_cast<size_t>(count));
    for (jsize index = 0; index < count; ++index) {
        jstring value = static_cast<jstring>(
            env->GetObjectArrayElement(scene_names, index)
        );
        if (value == nullptr) {
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            }
            ResetSceneProductionPolicy();
            return JNI_FALSE;
        }
        const char* utf = env->GetStringUTFChars(value, nullptr);
        if (utf == nullptr) {
            if (env->ExceptionCheck()) {
                env->ExceptionClear();
            }
            env->DeleteLocalRef(value);
            ResetSceneProductionPolicy();
            return JNI_FALSE;
        }
        names.emplace_back(utf);
        env->ReleaseStringUTFChars(value, utf);
        env->DeleteLocalRef(value);
    }

    return ReplaceBlockedScenes(names) ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeResetSceneProductionPolicy(
    JNIEnv*,
    jclass
) {
    ResetSceneProductionPolicy();
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeSetCapturePaused(
    JNIEnv*,
    jclass,
    jboolean paused
) {
    SetCapturePaused(paused == JNI_TRUE);
}

extern "C" JNIEXPORT void JNICALL
Java_com_quarty_housamoembedtrans_MainHook_nativeSetTaskProductionPaused(
    JNIEnv*,
    jclass,
    jboolean paused
) {
    het::translation::translation_dispatcher::SetTaskProductionPaused(
        paused == JNI_TRUE);
}
