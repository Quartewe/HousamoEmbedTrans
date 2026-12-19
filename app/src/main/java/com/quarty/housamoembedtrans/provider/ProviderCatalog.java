package com.quarty.housamoembedtrans.provider;

import com.quarty.housamoembedtrans.provider.preset.AntLingPreset;
import com.quarty.housamoembedtrans.provider.preset.AnthropicPreset;
import com.quarty.housamoembedtrans.provider.preset.AzurePreset;
import com.quarty.housamoembedtrans.provider.preset.BasetenPreset;
import com.quarty.housamoembedtrans.provider.preset.CerebrasPreset;
import com.quarty.housamoembedtrans.provider.preset.CloudflarePresets;
import com.quarty.housamoembedtrans.provider.preset.DeepseekPreset;
import com.quarty.housamoembedtrans.provider.preset.FireworksPreset;
import com.quarty.housamoembedtrans.provider.preset.GithubCopilotPreset;
import com.quarty.housamoembedtrans.provider.preset.GooglePreset;
import com.quarty.housamoembedtrans.provider.preset.GroqPreset;
import com.quarty.housamoembedtrans.provider.preset.HuggingfacePreset;
import com.quarty.housamoembedtrans.provider.preset.KimiCodingPreset;
import com.quarty.housamoembedtrans.provider.preset.MetaPreset;
import com.quarty.housamoembedtrans.provider.preset.MinimaxPresets;
import com.quarty.housamoembedtrans.provider.preset.MistralPreset;
import com.quarty.housamoembedtrans.provider.preset.MoonshotPresets;
import com.quarty.housamoembedtrans.provider.preset.NvidiaPreset;
import com.quarty.housamoembedtrans.provider.preset.OpenaiPreset;
import com.quarty.housamoembedtrans.provider.preset.OpencodePresets;
import com.quarty.housamoembedtrans.provider.preset.OpenRouterPreset;
import com.quarty.housamoembedtrans.provider.preset.QwenTokenPlanPresets;
import com.quarty.housamoembedtrans.provider.preset.TogetherPreset;
import com.quarty.housamoembedtrans.provider.preset.VercelAiGatewayPreset;
import com.quarty.housamoembedtrans.provider.preset.XaiPreset;
import com.quarty.housamoembedtrans.provider.preset.XiaomiPresets;
import com.quarty.housamoembedtrans.provider.preset.ZaiPresets;

import org.json.JSONObject;

import java.net.URI;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/** Built-in Pi provider presets. Each preset class is registered in {@link #all()}. */
public final class ProviderCatalog {
    public static final String CUSTOM = "";
    public static final String FIELD_RESOURCE = "resource";
    public static final String FIELD_ACCOUNT = "account";
    public static final String FIELD_GATEWAY = "gateway";

    private ProviderCatalog() {
        throw new AssertionError("No instances");
    }

    public static List<ProviderPreset> all() {
        List<ProviderPreset> presets = new ArrayList<>();
        Collections.addAll(presets, PRESETS);
        return Collections.unmodifiableList(presets);
    }

    public static ProviderPreset find(String id) {
        if (id == null || id.trim().isEmpty() || "custom".equals(id)) {
            return null;
        }
        String wanted = id.trim();
        for (ProviderPreset preset : PRESETS) {
            if (preset.id.equals(wanted)) {
                return preset;
            }
        }
        return null;
    }

    /**
     * Uses the saved URL, then substitutes preset placeholders. A URL the user
     * already rewrote without placeholders is left unchanged.
     */
    public static String resolveBaseUrl(
        String presetId,
        String configuredBaseUrl,
        JSONObject fields
    ) {
        ProviderPreset preset = find(presetId);
        String url = configuredBaseUrl == null ? "" : configuredBaseUrl.trim();
        if (url.isEmpty() && preset != null) {
            url = preset.baseUrl;
        }
        return substitute(url, fields);
    }

    /**
     * Effective target host for credential scoping across preset, custom and
     * protocol switches. Empty URLs fall back to the active preset or protocol
     * default, and unfilled preset placeholders normalize to a synthetic label.
     */
    public static String effectiveHost(
        String protocol,
        String presetId,
        String configuredBaseUrl,
        JSONObject fields
    ) {
        ProviderPreset preset = find(presetId);
        String url = configuredBaseUrl == null ? "" : configuredBaseUrl.trim();
        if (url.isEmpty() && preset != null) {
            url = preset.baseUrl;
        }
        if (url.isEmpty()) {
            if (!ProviderWire.isKnownProtocol(protocol)) {
                return null;
            }
            url = ProviderWire.resolveModelsEndpoint(protocol, "");
        } else {
            url = substituteForHost(url, fields);
        }
        return parseNormalizedHost(url);
    }

    public static boolean shouldClearApiKey(String previousHost, String nextHost) {
        return previousHost == null || nextHost == null || !previousHost.equals(nextHost);
    }

    static String substitute(String url, JSONObject fields) {
        String resolved = url;
        resolved = replaceToken(resolved, FIELD_RESOURCE, fields);
        resolved = replaceToken(resolved, FIELD_ACCOUNT, fields);
        resolved = replaceToken(resolved, FIELD_GATEWAY, fields);
        if (resolved.indexOf('{') >= 0) {
            throw new PlaceholderException(
                null,
                "provider URL still contains an unfilled placeholder"
            );
        }
        return resolved;
    }

    private static String replaceToken(String url, String field, JSONObject fields) {
        String token = "{" + field + "}";
        if (!url.contains(token)) {
            return url;
        }
        String value = presetFieldText(fields == null ? null : fields.opt(field));
        if (value.isEmpty() || value.indexOf('/') >= 0 || value.indexOf(' ') >= 0
            || value.indexOf('{') >= 0) {
            throw new PlaceholderException(
                field,
                "provider field " + field + " is missing"
            );
        }
        return url.replace(token, value);
    }

    private static String substituteForHost(String url, JSONObject fields) {
        String resolved = url;
        resolved = replaceTokenForHost(resolved, FIELD_RESOURCE, fields);
        resolved = replaceTokenForHost(resolved, FIELD_ACCOUNT, fields);
        resolved = replaceTokenForHost(resolved, FIELD_GATEWAY, fields);
        return resolved;
    }

    private static String replaceTokenForHost(String url, String field, JSONObject fields) {
        String token = "{" + field + "}";
        if (!url.contains(token)) {
            return url;
        }
        String value = presetFieldText(fields == null ? null : fields.opt(field));
        if (value.isEmpty() || value.indexOf('/') >= 0 || value.indexOf(' ') >= 0
            || value.indexOf('{') >= 0) {
            value = "provider";
        }
        return url.replace(token, value);
    }

    /** Only strings can populate preset inputs. In particular, JSONObject.NULL is not "null". */
    public static String presetFieldText(Object raw) {
        return raw instanceof String ? ((String) raw).trim() : "";
    }

    private static String parseNormalizedHost(String url) {
        try {
            String host = new URI(url).getHost();
            if (host == null || host.isEmpty()) {
                return null;
            }
            String normalized = host.toLowerCase(Locale.ROOT);
            while (normalized.endsWith(".")) {
                normalized = normalized.substring(0, normalized.length() - 1);
            }
            return normalized.isEmpty() ? null : normalized;
        } catch (Exception error) {
            return null;
        }
    }

    /**
     * A preset URL that cannot be resolved. {@code field} names the field that is
     * missing, or is null when a placeholder is not a preset field.
     */
    public static final class PlaceholderException extends IllegalArgumentException {
        public final String field;

        PlaceholderException(String field, String message) {
            super(message);
            this.field = field;
        }
    }

    private static final ProviderPreset[] PRESETS = {
        AntLingPreset.PRESET,
        AnthropicPreset.PRESET,
        AzurePreset.PRESET,
        BasetenPreset.PRESET,
        CerebrasPreset.PRESET,
        CloudflarePresets.GATEWAY,
        CloudflarePresets.WORKERS,
        DeepseekPreset.PRESET,
        FireworksPreset.PRESET,
        GithubCopilotPreset.PRESET,
        GooglePreset.PRESET,
        GroqPreset.PRESET,
        HuggingfacePreset.PRESET,
        KimiCodingPreset.PRESET,
        MetaPreset.PRESET,
        MinimaxPresets.GLOBAL,
        MinimaxPresets.CN,
        MistralPreset.PRESET,
        MoonshotPresets.GLOBAL,
        MoonshotPresets.CN,
        NvidiaPreset.PRESET,
        OpenaiPreset.PRESET,
        OpencodePresets.ZEN,
        OpencodePresets.GO,
        OpenRouterPreset.PRESET,
        QwenTokenPlanPresets.GLOBAL,
        QwenTokenPlanPresets.CN,
        QwenTokenPlanPresets.INDIVIDUAL,
        QwenTokenPlanPresets.INDIVIDUAL_CN,
        TogetherPreset.PRESET,
        VercelAiGatewayPreset.PRESET,
        XaiPreset.PRESET,
        XiaomiPresets.API,
        XiaomiPresets.AMS,
        XiaomiPresets.CN,
        XiaomiPresets.SGP,
        ZaiPresets.GLOBAL,
        ZaiPresets.CN,
    };
}
