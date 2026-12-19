package com.quarty.housamoembedtrans.provider;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.UnsupportedEncodingException;
import java.net.URLEncoder;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Wire format for the chat APIs Pi custom providers register.
 *
 * <p>Stored {@code openai} is Pi's {@code openai-completions}. {@code openai-responses},
 * {@code anthropic} ({@code anthropic-messages}) and {@code google-generative-ai}
 * follow the same ids. Request bodies here are the text-only translation shape:
 * one system prompt and one user message, optional thinking, no tools.</p>
 */
public final class ProviderWire {
    public static final String OPENAI = "openai";
    public static final String OPENAI_RESPONSES = "openai-responses";
    public static final String ANTHROPIC = "anthropic";
    public static final String GOOGLE = "google-generative-ai";

    /** OpenAI Responses rejects max_output_tokens below 16. */
    public static final int RESPONSES_MIN_OUTPUT_TOKENS = 16;

    private static final String OPENAI_ORIGIN = "https://api.openai.com/v1";
    private static final String ANTHROPIC_ORIGIN = "https://api.anthropic.com";
    private static final String GOOGLE_ORIGIN =
        "https://generativelanguage.googleapis.com/v1beta";
    private static final Pattern GOOGLE_MODEL_GENERATION =
        Pattern.compile("(?:^|[^A-Za-z0-9])(?:gemini|gemma)-(\\d+)", Pattern.CASE_INSENSITIVE);

    private ProviderWire() {
        throw new AssertionError("No instances");
    }

    /** Refusal or content-filter stop that the caller maps to a generation failure. */
    public static final class AbnormalStop extends IllegalArgumentException {
        public final String reason;

        AbnormalStop(String reason) {
            super(reason);
            this.reason = reason;
        }
    }

    /** Mutable stream flags shared with the transport loop. */
    public static final class StreamProgress {
        public boolean terminalEventSeen;
        public boolean streamTerminated;
        public String stopReason = "";
        public boolean sawText;
    }

    /** Recognizes a preset base URL that already ends in a version or compatibility path. */
    public static boolean hasExplicitApiPath(String configuredBaseUrl) {
        String baseUrl = stripTrailingSlashes(configuredBaseUrl);
        return endsWithVersionPath(baseUrl)
            || baseUrl.endsWith("/compat")
            || baseUrl.endsWith("/responses")
            || baseUrl.endsWith("/messages")
            || baseUrl.endsWith("/chat/completions")
            || baseUrl.endsWith("/models");
    }

    private static boolean isRootResponsesProvider(String configuredBaseUrl) {
        String baseUrl = stripTrailingSlashes(configuredBaseUrl);
        return baseUrl.endsWith("api.individual.githubcopilot.com");
    }

    private static boolean endsWithVersionPath(String baseUrl) {
        int lastSlash = baseUrl.lastIndexOf('/');
        if (lastSlash < 0) {
            return false;
        }
        String tail = baseUrl.substring(lastSlash + 1);
        return tail.matches("v[0-9]+");
    }

    public static final class ParsedText {
        public final String text;
        public final String stopReason;

        ParsedText(String text, String stopReason) {
            this.text = text == null ? "" : text;
            this.stopReason = stopReason == null ? "" : stopReason;
        }
    }

    public static boolean isKnownProtocol(String protocol) {
        return OPENAI.equals(protocol)
            || OPENAI_RESPONSES.equals(protocol)
            || ANTHROPIC.equals(protocol)
            || GOOGLE.equals(protocol);
    }

    public static String mergeSystemIntoUser(String systemPrompt, String userContent) {
        return "<instructions>\n"
            + systemPrompt
            + "\n</instructions>\n\n"
            + userContent;
    }

    public static JSONObject buildChatBody(
        String protocol,
        String model,
        String systemPrompt,
        String userContent,
        boolean mergeSystem,
        Boolean stream,
        Integer maxOutputTokens,
        boolean sendThinking,
        String thinkingEffort,
        int thinkingBudgetTokens
    ) throws Exception {
        if (!isKnownProtocol(protocol)) {
            throw new IllegalArgumentException("unsupported API protocol: " + protocol);
        }
        if (OPENAI.equals(protocol)) {
            return openAiChat(
                model, systemPrompt, userContent, mergeSystem, stream,
                maxOutputTokens, sendThinking, thinkingEffort
            );
        }
        if (OPENAI_RESPONSES.equals(protocol)) {
            return openAiResponses(
                model, systemPrompt, userContent, mergeSystem, stream,
                maxOutputTokens, sendThinking, thinkingEffort
            );
        }
        if (ANTHROPIC.equals(protocol)) {
            return anthropic(
                model, systemPrompt, userContent, mergeSystem, stream,
                maxOutputTokens, sendThinking, thinkingBudgetTokens
            );
        }
        return google(
            model, systemPrompt, userContent, mergeSystem,
            maxOutputTokens, sendThinking, thinkingEffort, thinkingBudgetTokens
        );
    }

    public static String resolveGenerationEndpoint(
        String protocol,
        String configuredBaseUrl,
        String model,
        boolean streaming
    ) {
        String baseUrl = configuredBaseUrl == null ? "" : configuredBaseUrl.trim();
        boolean explicitApiPath = hasExplicitApiPath(baseUrl);
        if (OPENAI.equals(protocol)) {
            if (baseUrl.isEmpty()) {
                baseUrl = OPENAI_ORIGIN;
            }
            baseUrl = stripTrailingSlashes(baseUrl);
            if (baseUrl.endsWith("/chat/completions")) {
                return baseUrl;
            }
            return baseUrl.endsWith("/v1")
                ? baseUrl + "/chat/completions"
                : baseUrl + (explicitApiPath ? "/chat/completions" : "/v1/chat/completions");
        }
        if (ANTHROPIC.equals(protocol)) {
            if (baseUrl.isEmpty()) {
                baseUrl = ANTHROPIC_ORIGIN;
            }
            baseUrl = stripTrailingSlashes(baseUrl);
            if (baseUrl.endsWith("/v1/messages")) {
                return baseUrl;
            }
            return baseUrl.endsWith("/v1")
                ? baseUrl + "/messages"
                : baseUrl + (explicitApiPath ? "/messages" : "/v1/messages");
        }
        if (OPENAI_RESPONSES.equals(protocol)) {
            if (baseUrl.isEmpty()) {
                baseUrl = OPENAI_ORIGIN;
            }
            baseUrl = stripTrailingSlashes(baseUrl);
            if (baseUrl.endsWith("/responses")) {
                return baseUrl;
            }
            if (baseUrl.endsWith("/chat/completions")) {
                baseUrl = baseUrl.substring(0, baseUrl.length() - "/chat/completions".length());
                baseUrl = stripTrailingSlashes(baseUrl);
            }
            if (isRootResponsesProvider(baseUrl)) {
                return baseUrl + "/responses";
            }
            return baseUrl.endsWith("/v1")
                ? baseUrl + "/responses"
                : baseUrl + (explicitApiPath ? "/responses" : "/v1/responses");
        }
        if (!GOOGLE.equals(protocol)) {
            throw new IllegalArgumentException("unsupported API protocol: " + protocol);
        }
        return googleEndpoint(baseUrl, model, streaming);
    }

    public static String resolveModelsEndpoint(String protocol, String configuredBaseUrl) {
        if (!isKnownProtocol(protocol)) {
            throw new IllegalArgumentException("unsupported API protocol: " + protocol);
        }
        String baseUrl = configuredBaseUrl == null ? "" : configuredBaseUrl.trim();
        boolean explicitApiPath = hasExplicitApiPath(baseUrl);
        if (GOOGLE.equals(protocol)) {
            return googleModelsEndpoint(baseUrl);
        }
        if (baseUrl.isEmpty()) {
            baseUrl = OPENAI.equals(protocol) || OPENAI_RESPONSES.equals(protocol)
                ? OPENAI_ORIGIN
                : ANTHROPIC_ORIGIN + "/v1";
        }
        baseUrl = stripTrailingSlashes(baseUrl);
        if (OPENAI.equals(protocol) && baseUrl.endsWith("/chat/completions")) {
            baseUrl = baseUrl.substring(0, baseUrl.length() - "/chat/completions".length());
        } else if (OPENAI_RESPONSES.equals(protocol) && baseUrl.endsWith("/responses")) {
            baseUrl = baseUrl.substring(0, baseUrl.length() - "/responses".length());
        } else if (ANTHROPIC.equals(protocol) && baseUrl.endsWith("/messages")) {
            baseUrl = baseUrl.substring(0, baseUrl.length() - "/messages".length());
        }
        baseUrl = stripTrailingSlashes(baseUrl);
        if (baseUrl.endsWith("/models")) {
            return baseUrl;
        }
        if (isRootResponsesProvider(baseUrl)) {
            return baseUrl + "/models";
        }
        return baseUrl.endsWith("/v1")
            ? baseUrl + "/models"
            : baseUrl + (explicitApiPath ? "/models" : "/v1/models");
    }

    public static final String AUTH_BEARER = "bearer";
    public static final String AUTH_X_API_KEY = "x-api-key";
    public static final String AUTH_X_GOOG_API_KEY = "x-goog-api-key";
    public static final String AUTH_API_KEY = "api-key";
    public static final String AUTH_CF_AIG = "cf-aig-authorization";

    public static String defaultAuthStyle(String protocol) {
        if (ANTHROPIC.equals(protocol)) {
            return AUTH_X_API_KEY;
        }
        if (GOOGLE.equals(protocol)) {
            return AUTH_X_GOOG_API_KEY;
        }
        if (OPENAI.equals(protocol) || OPENAI_RESPONSES.equals(protocol)) {
            return AUTH_BEARER;
        }
        throw new IllegalArgumentException("unsupported API protocol: " + protocol);
    }

    public static Map<String, String> generationHeaders(
        String protocol,
        String apiKey,
        String userAgent,
        boolean anthropicThinkingBeta,
        String authStyle,
        Map<String, String> extraHeaders
    ) {
        LinkedHashMap<String, String> headers = new LinkedHashMap<>();
        headers.put("User-Agent", userAgent == null || userAgent.trim().isEmpty()
            ? "HousamoEmbedTrans/1.0"
            : userAgent.trim());
        applyExtraHeaders(headers, extraHeaders);
        applyProtocolAuth(headers, protocol, apiKey, authStyle);
        if (ANTHROPIC.equals(protocol) && anthropicThinkingBeta) {
            headers.put("anthropic-beta", "extended-thinking-2025-02-19");
        }
        return headers;
    }

    /** Model listing uses the same key and static headers, and no thinking beta. */
    public static Map<String, String> modelListHeaders(
        String protocol,
        String apiKey,
        String userAgent,
        String authStyle,
        Map<String, String> extraHeaders
    ) {
        LinkedHashMap<String, String> headers = new LinkedHashMap<>();
        headers.put("User-Agent", userAgent == null || userAgent.trim().isEmpty()
            ? "HousamoEmbedTrans/1.0"
            : userAgent.trim());
        applyExtraHeaders(headers, extraHeaders);
        applyProtocolAuth(headers, protocol, apiKey, authStyle);
        return headers;
    }

    public static ParsedText parseComplete(
        String protocol,
        JSONObject response,
        boolean strictStop
    ) throws Exception {
        if (response.has("error") && !response.isNull("error")) {
            throw new IllegalArgumentException("provider returned an error response");
        }
        if (OPENAI.equals(protocol)) {
            return parseOpenAiComplete(response, strictStop);
        }
        if (OPENAI_RESPONSES.equals(protocol)) {
            return parseResponsesComplete(response, strictStop);
        }
        if (ANTHROPIC.equals(protocol)) {
            return parseAnthropicComplete(response);
        }
        if (GOOGLE.equals(protocol)) {
            return parseGoogleComplete(response, strictStop);
        }
        throw new IllegalArgumentException("unsupported API protocol: " + protocol);
    }

    /**
     * Returns the text delta to emit. An empty string means the event carried
     * no user-visible text. Updates progress for terminal markers.
     */
    public static String parseStreamEvent(
        String protocol,
        String eventName,
        String data,
        StreamProgress progress,
        boolean strictStop
    ) throws Exception {
        if (data == null) {
            return "";
        }
        if ("[DONE]".equals(data)) {
            progress.streamTerminated = true;
            progress.terminalEventSeen = true;
            return "";
        }
        if (OPENAI.equals(protocol)) {
            return parseOpenAiStream(data, progress, strictStop);
        }
        if (OPENAI_RESPONSES.equals(protocol)) {
            return parseResponsesStream(eventName, data, progress, strictStop);
        }
        if (ANTHROPIC.equals(protocol)) {
            return parseAnthropicStream(eventName, data, progress);
        }
        if (GOOGLE.equals(protocol)) {
            return parseGoogleStream(data, progress, strictStop);
        }
        throw new IllegalArgumentException("unsupported API protocol: " + protocol);
    }

    public static boolean isNormalStop(String protocol, String stopReason) {
        if (OPENAI.equals(protocol) || OPENAI_RESPONSES.equals(protocol)) {
            return "stop".equals(stopReason);
        }
        if (GOOGLE.equals(protocol)) {
            return "stop".equals(stopReason);
        }
        return "end_turn".equals(stopReason) || "stop_sequence".equals(stopReason);
    }

    public static List<String> parseModelIds(String responseBody) throws Exception {
        return parseModelIds(responseBody, null);
    }

    public static List<String> parseModelIds(String responseBody, String protocol) throws Exception {
        return parseModelIds(responseBody, protocol, true);
    }

    static List<String> parseModelListPage(String responseBody, String protocol) throws Exception {
        return parseModelIds(responseBody, protocol, false);
    }

    private static List<String> parseModelIds(
        String responseBody,
        String protocol,
        boolean requireModelIds
    ) throws Exception {
        JSONObject response = new JSONObject(responseBody);
        Set<String> uniqueIds = new LinkedHashSet<>();
        JSONArray data = response.optJSONArray("data");
        if (data != null) {
            for (int index = 0; index < data.length(); index++) {
                JSONObject model = data.optJSONObject(index);
                if (model == null) {
                    continue;
                }
                if (!isChatModel(model, protocol)) {
                    continue;
                }
                addModelId(uniqueIds, jsonString(model, "id", ""));
            }
        }
        if (uniqueIds.isEmpty()) {
            JSONArray models = response.optJSONArray("models");
            if (models != null) {
                for (int index = 0; index < models.length(); index++) {
                    JSONObject model = models.optJSONObject(index);
                    if (model == null) {
                        continue;
                    }
                    if (!isChatModel(model, protocol)) {
                        continue;
                    }
                    String name = jsonString(model, "name", "");
                    if (name.isEmpty()) {
                        name = jsonString(model, "id", "");
                    }
                    if (name.startsWith("models/")) {
                        name = name.substring("models/".length());
                    }
                    addModelId(uniqueIds, name);
                }
            }
        }
        if (requireModelIds && uniqueIds.isEmpty()) {
            throw new IllegalArgumentException(
                "model list response contains no model IDs"
            );
        }
        return new ArrayList<>(uniqueIds);
    }

    public static String nextModelPageToken(String responseBody) throws Exception {
        return jsonString(new JSONObject(responseBody), "nextPageToken", "").trim();
    }

    private static void addModelId(Set<String> ids, String id) {
        String trimmed = id == null ? "" : id.trim();
        if (!trimmed.isEmpty()) {
            ids.add(trimmed);
        }
    }

    private static boolean isChatModel(JSONObject model, String protocol) {
        String type = jsonString(model, "type", "").toLowerCase(Locale.ROOT);
        if (isNonChatModelType(type)) {
            return false;
        }
        JSONArray methods = GOOGLE.equals(protocol)
            ? model.optJSONArray("supportedGenerationMethods")
            : null;
        if (methods == null) {
            return true;
        }
        for (int index = 0; index < methods.length(); index++) {
            if (methods.opt(index) instanceof String
                && "generateContent".equalsIgnoreCase((String) methods.opt(index))) {
                return true;
            }
        }
        return false;
    }

    /**
     * Catalog {@code type} values that are not conversational text models, as published by
     * OpenCode and Vercel AI Gateway. Every other type stays listed: Anthropic labels chat
     * models {@code model}, and catalogs without {@code type} are left untouched.
     */
    private static boolean isNonChatModelType(String type) {
        return "decision".equals(type)
            || "embedding".equals(type)
            || "image".equals(type)
            || "video".equals(type)
            || "speech".equals(type)
            || "transcription".equals(type)
            || "realtime".equals(type)
            || "reranking".equals(type);
    }

    private static void applyExtraHeaders(
        Map<String, String> headers,
        Map<String, String> extraHeaders
    ) {
        if (extraHeaders == null) {
            return;
        }
        for (Map.Entry<String, String> entry : extraHeaders.entrySet()) {
            if (entry.getKey() == null || entry.getKey().trim().isEmpty() || entry.getValue() == null) {
                continue;
            }
            headers.put(entry.getKey(), entry.getValue());
        }
    }

    private static void applyProtocolAuth(
        Map<String, String> headers,
        String protocol,
        String apiKey,
        String authStyle
    ) {
        if (!isKnownProtocol(protocol)) {
            throw new IllegalArgumentException("unsupported API protocol: " + protocol);
        }
        String style = authStyle == null || authStyle.trim().isEmpty()
            ? defaultAuthStyle(protocol)
            : authStyle.trim().toLowerCase(Locale.ROOT);
        String key = apiKey == null ? "" : apiKey.trim();
        if (AUTH_BEARER.equals(style)) {
            if (!key.isEmpty()) {
                headers.put("Authorization", "Bearer " + key);
            }
        } else if (AUTH_X_API_KEY.equals(style)) {
            if (!key.isEmpty()) {
                headers.put("x-api-key", key);
            }
        } else if (AUTH_X_GOOG_API_KEY.equals(style)) {
            if (!key.isEmpty()) {
                headers.put("x-goog-api-key", key);
            }
        } else if (AUTH_API_KEY.equals(style)) {
            if (!key.isEmpty()) {
                headers.put("api-key", key);
            }
        } else if (AUTH_CF_AIG.equals(style)) {
            headers.remove("Authorization");
            headers.remove("x-api-key");
            if (!key.isEmpty()) {
                headers.put("cf-aig-authorization", "Bearer " + key);
            }
        } else {
            throw new IllegalArgumentException("unsupported auth style: " + authStyle);
        }
        if (ANTHROPIC.equals(protocol)) {
            headers.put("anthropic-version", "2023-06-01");
        }
    }


    private static JSONObject openAiChat(
        String model,
        String systemPrompt,
        String userContent,
        boolean mergeSystem,
        Boolean stream,
        Integer maxOutputTokens,
        boolean sendThinking,
        String thinkingEffort
    ) throws Exception {
        JSONArray messages = new JSONArray();
        if (mergeSystem) {
            messages.put(new JSONObject()
                .put("role", "user")
                .put("content", mergeSystemIntoUser(systemPrompt, userContent)));
        } else {
            messages
                .put(new JSONObject().put("role", "system").put("content", systemPrompt))
                .put(new JSONObject().put("role", "user").put("content", userContent));
        }
        JSONObject body = new JSONObject()
            .put("model", model)
            .put("messages", messages);
        if (maxOutputTokens != null) {
            body.put("max_tokens", maxOutputTokens);
        }
        if (stream != null) {
            body.put("stream", stream);
        }
        if (sendThinking) {
            body.put("reasoning_effort", thinkingEffort);
        }
        return body;
    }

    private static JSONObject openAiResponses(
        String model,
        String systemPrompt,
        String userContent,
        boolean mergeSystem,
        Boolean stream,
        Integer maxOutputTokens,
        boolean sendThinking,
        String thinkingEffort
    ) throws Exception {
        String userText = mergeSystem
            ? mergeSystemIntoUser(systemPrompt, userContent)
            : userContent;
        JSONArray input = new JSONArray();
        if (!mergeSystem) {
            // Pi uses the developer role for reasoning models and system otherwise.
            input.put(new JSONObject()
                .put("role", sendThinking ? "developer" : "system")
                .put("content", systemPrompt));
        }
        input.put(new JSONObject()
            .put("role", "user")
            .put("content", new JSONArray().put(new JSONObject()
                .put("type", "input_text")
                .put("text", userText))));
        JSONObject body = new JSONObject()
            .put("model", model)
            .put("input", input)
            .put("store", false);
        if (maxOutputTokens != null) {
            body.put(
                "max_output_tokens",
                Math.max(maxOutputTokens, RESPONSES_MIN_OUTPUT_TOKENS)
            );
        }
        if (stream != null) {
            body.put("stream", stream);
        }
        if (sendThinking) {
            body.put("reasoning", new JSONObject().put("effort", thinkingEffort));
        }
        return body;
    }

    private static JSONObject anthropic(
        String model,
        String systemPrompt,
        String userContent,
        boolean mergeSystem,
        Boolean stream,
        Integer maxOutputTokens,
        boolean sendThinking,
        int thinkingBudgetTokens
    ) throws Exception {
        JSONArray messages = new JSONArray().put(new JSONObject()
            .put("role", "user")
            .put(
                "content",
                mergeSystem ? mergeSystemIntoUser(systemPrompt, userContent) : userContent
            ));
        JSONObject body = new JSONObject()
            .put("model", model)
            .put("messages", messages);
        if (maxOutputTokens != null) {
            body.put("max_tokens", maxOutputTokens);
        }
        if (stream != null) {
            body.put("stream", stream);
        }
        if (!mergeSystem) {
            body.put("system", systemPrompt);
        }
        if (sendThinking) {
            body.put("thinking", new JSONObject()
                .put("type", "enabled")
                .put("budget_tokens", thinkingBudgetTokens));
        }
        return body;
    }

    private static JSONObject google(
        String model,
        String systemPrompt,
        String userContent,
        boolean mergeSystem,
        Integer maxOutputTokens,
        boolean sendThinking,
        String thinkingEffort,
        int thinkingBudgetTokens
    ) throws Exception {
        String userText = mergeSystem
            ? mergeSystemIntoUser(systemPrompt, userContent)
            : userContent;
        JSONObject body = new JSONObject()
            .put("contents", new JSONArray().put(new JSONObject()
                .put("role", "user")
                .put("parts", new JSONArray().put(new JSONObject().put("text", userText)))));
        if (!mergeSystem) {
            body.put("systemInstruction", new JSONObject()
                .put("parts", new JSONArray().put(new JSONObject().put("text", systemPrompt))));
        }
        JSONObject generation = new JSONObject();
        if (maxOutputTokens != null) {
            generation.put("maxOutputTokens", maxOutputTokens);
        }
        if (sendThinking) {
            JSONObject thinking = new JSONObject();
            if (usesGoogleThinkingLevel(model)) {
                thinking.put("thinkingLevel", googleThinkingLevel(thinkingEffort));
            } else {
                thinking.put("thinkingBudget", thinkingBudgetTokens);
            }
            generation.put("thinkingConfig", thinking);
        }
        if (generation.length() > 0) {
            body.put("generationConfig", generation);
        }
        return body;
    }

    static boolean usesGoogleThinkingLevel(String model) {
        if (model == null) {
            return false;
        }
        Matcher matcher = GOOGLE_MODEL_GENERATION.matcher(model);
        if (!matcher.find()) {
            return false;
        }
        try {
            return Integer.parseInt(matcher.group(1)) >= 3;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    private static String jsonString(JSONObject object, String key, String fallback) {
        Object value = object == null ? null : object.opt(key);
        return value instanceof String ? (String) value : fallback;
    }

    private static String googleThinkingLevel(String effort) {
        if (effort == null) {
            return "HIGH";
        }
        switch (effort.trim().toLowerCase(Locale.ROOT)) {
            case "minimal":
                return "MINIMAL";
            case "low":
                return "LOW";
            case "medium":
                return "MEDIUM";
            case "high":
            case "xhigh":
            case "max":
            default:
                return "HIGH";
        }
    }

    private static String googleEndpoint(String baseUrl, String model, boolean streaming) {
        String method = streaming ? "streamGenerateContent" : "generateContent";
        String base = baseUrl == null || baseUrl.isEmpty() ? GOOGLE_ORIGIN : baseUrl;
        base = stripTrailingSlashes(base);
        String url;
        if (base.contains("/models/")) {
            int models = base.indexOf("/models/");
            String prefix = base.substring(0, models + "/models/".length());
            String modelId = normalizeGoogleModelId(model);
            url = prefix + urlEncode(modelId) + ":" + method;
        } else if (base.contains(":streamGenerateContent")) {
            url = base.replace(":streamGenerateContent", ":" + method);
        } else if (base.contains(":generateContent")) {
            url = base.replace(":generateContent", ":" + method);
        } else {
            String modelId = normalizeGoogleModelId(model);
            url = base + "/models/" + urlEncode(modelId) + ":" + method;
        }
        if (!streaming) {
            return removeQueryParam(url, "alt");
        }
        if (url.contains("alt=sse")) {
            return url;
        }
        return url + (url.contains("?") ? "&" : "?") + "alt=sse";
    }

    private static String googleModelsEndpoint(String baseUrl) {
        String base = baseUrl == null || baseUrl.isEmpty() ? GOOGLE_ORIGIN : baseUrl;
        int query = base.indexOf('?');
        if (query >= 0) {
            base = base.substring(0, query);
        }
        base = stripTrailingSlashes(base);
        int models = base.indexOf("/models/");
        if (models >= 0
            && (base.contains(":generateContent") || base.contains(":streamGenerateContent"))) {
            base = base.substring(0, models);
        }
        base = stripTrailingSlashes(base);
        if (base.endsWith("/models")) {
            return base;
        }
        return base + "/models";
    }

    private static String normalizeGoogleModelId(String model) {
        String id = model == null ? "" : model.trim();
        if (id.startsWith("models/")) {
            id = id.substring("models/".length());
        }
        if (id.isEmpty()) {
            throw new IllegalArgumentException("Model is empty");
        }
        return id;
    }

    private static String urlEncode(String value) {
        try {
            return URLEncoder.encode(value, "UTF-8").replace("+", "%20");
        } catch (UnsupportedEncodingException impossible) {
            throw new IllegalStateException("UTF-8 is unavailable", impossible);
        }
    }

    private static ParsedText parseOpenAiComplete(JSONObject response, boolean strictStop)
        throws Exception {
        JSONObject choice = response.getJSONArray("choices").getJSONObject(0);
        JSONObject message = choice.getJSONObject("message");
        if (strictStop && message.opt("refusal") instanceof String
            && !message.getString("refusal").isEmpty()) {
            throw new AbnormalStop("refusal");
        }
        if (strictStop && "content_filter".equals(jsonString(choice, "finish_reason", ""))) {
            throw new AbnormalStop("content_filter");
        }
        Object content = message.opt("content");
        if (!(content instanceof String)) {
            throw new IllegalArgumentException(
                "provider response message.content must be a string"
            );
        }
        return new ParsedText((String) content, jsonString(choice, "finish_reason", ""));
    }

    private static ParsedText parseResponsesComplete(JSONObject response, boolean strictStop)
        throws Exception {
        String status = jsonString(response, "status", "");
        if ("failed".equals(status) || "cancelled".equals(status)) {
            throw new IllegalArgumentException("provider returned an error response");
        }
        RefusalText extracted = responsesText(response);
        if (strictStop && extracted.refusal) {
            throw new AbnormalStop("refusal");
        }
        String stop = responsesStop(status, response);
        if (strictStop && "content_filter".equals(stop)) {
            throw new AbnormalStop("content_filter");
        }
        if (!strictStop && stop.isEmpty() && !extracted.text.isEmpty()) {
            stop = "stop";
        }
        return new ParsedText(extracted.text, stop);
    }

    private static ParsedText parseAnthropicComplete(JSONObject response) throws Exception {
        JSONArray blocks = response.getJSONArray("content");
        StringBuilder content = new StringBuilder();
        for (int index = 0; index < blocks.length(); index++) {
            JSONObject block = blocks.getJSONObject(index);
            if ("text".equals(jsonString(block, "type", ""))) {
                Object value = block.opt("text");
                if (!(value instanceof String)) {
                    throw new IllegalArgumentException(
                        "provider text block must contain a string"
                    );
                }
                content.append((String) value);
            }
        }
        return new ParsedText(content.toString(), jsonString(response, "stop_reason", ""));
    }

    private static ParsedText parseGoogleComplete(JSONObject response, boolean strictStop)
        throws Exception {
        if (googleBlocked(response)) {
            if (strictStop) {
                throw new AbnormalStop("content_filter");
            }
            return new ParsedText("", "content_filter");
        }
        GoogleText extracted = googleText(response);
        if (strictStop && "content_filter".equals(extracted.stopReason)) {
            throw new AbnormalStop("content_filter");
        }
        String stop = extracted.stopReason;
        if (!strictStop && stop.isEmpty() && !extracted.text.isEmpty()) {
            stop = "stop";
        }
        return new ParsedText(extracted.text, stop);
    }

    private static String parseOpenAiStream(
        String data,
        StreamProgress progress,
        boolean strictStop
    ) throws Exception {
        JSONObject event = new JSONObject(data);
        JSONObject error = event.optJSONObject("error");
        if (error != null) {
            throw new IllegalArgumentException(
                "provider stream error: " + jsonString(error, "message", error.toString())
            );
        }
        JSONArray choices = event.optJSONArray("choices");
        if (choices == null || choices.length() == 0) {
            return "";
        }
        JSONObject choice = choices.optJSONObject(0);
        if (choice == null) {
            return "";
        }
        String text = "";
        JSONObject delta = choice.optJSONObject("delta");
        if (delta != null) {
            if (strictStop && delta.opt("refusal") instanceof String
                && !delta.getString("refusal").isEmpty()) {
                throw new AbnormalStop("refusal");
            }
            Object content = delta.opt("content");
            if (content instanceof String && !((String) content).isEmpty()) {
                text = (String) content;
                progress.sawText = true;
            }
        }
        Object finishValue = choice.opt("finish_reason");
        if (finishValue instanceof String && !((String) finishValue).isEmpty()) {
            progress.stopReason = (String) finishValue;
            progress.terminalEventSeen = true;
            if (strictStop && "content_filter".equals(progress.stopReason)) {
                throw new AbnormalStop("content_filter");
            }
        }
        return text;
    }

    private static String parseResponsesStream(
        String eventName,
        String data,
        StreamProgress progress,
        boolean strictStop
    ) throws Exception {
        JSONObject event = new JSONObject(data);
        String type = jsonString(event, "type", eventName == null ? "" : eventName);
        if ("error".equals(type)) {
            throw new IllegalArgumentException(
                "provider stream error: " + jsonString(event, "message", event.toString())
            );
        }
        if ("response.failed".equals(type)) {
            throw new IllegalArgumentException("provider returned an error response");
        }
        if ("response.output_text.delta".equals(type)) {
            String delta = jsonString(event, "delta", "");
            if (!delta.isEmpty()) {
                progress.sawText = true;
            }
            return delta;
        }
        if ("response.refusal.delta".equals(type)) {
            if (strictStop && !jsonString(event, "delta", "").isEmpty()) {
                throw new AbnormalStop("refusal");
            }
            return "";
        }
        if ("response.completed".equals(type) || "response.incomplete".equals(type)) {
            JSONObject response = event.optJSONObject("response");
            if (response == null) {
                response = event;
            }
            RefusalText extracted = responsesText(response);
            if (strictStop && extracted.refusal) {
                throw new AbnormalStop("refusal");
            }
            progress.stopReason = responsesStop(jsonString(response, "status", ""), response);
            if (progress.stopReason.isEmpty() && "response.completed".equals(type)) {
                progress.stopReason = "stop";
            }
            if (strictStop && "content_filter".equals(progress.stopReason)) {
                throw new AbnormalStop("content_filter");
            }
            progress.terminalEventSeen = !progress.stopReason.isEmpty();
            progress.streamTerminated = progress.terminalEventSeen;
            if (!progress.sawText && !extracted.text.isEmpty()) {
                progress.sawText = true;
                return extracted.text;
            }
            return "";
        }
        return "";
    }

    private static String parseAnthropicStream(
        String eventName,
        String data,
        StreamProgress progress
    ) throws Exception {
        JSONObject event = new JSONObject(data);
        String type = jsonString(event, "type", eventName == null ? "" : eventName);
        if ("error".equals(type)) {
            JSONObject error = event.optJSONObject("error");
            throw new IllegalArgumentException(
                "provider stream error: "
                    + (error == null
                        ? event.toString()
                        : jsonString(error, "message", error.toString()))
            );
        }
        if ("content_block_delta".equals(type)) {
            JSONObject delta = event.optJSONObject("delta");
            if (delta != null && "text_delta".equals(jsonString(delta, "type", ""))) {
                String text = jsonString(delta, "text", "");
                if (!text.isEmpty()) {
                    progress.sawText = true;
                    return text;
                }
            }
            return "";
        }
        if ("message_delta".equals(type)) {
            JSONObject delta = event.optJSONObject("delta");
            if (delta != null) {
                progress.stopReason = jsonString(delta, "stop_reason", progress.stopReason);
            }
            return "";
        }
        if ("message_stop".equals(type)) {
            progress.streamTerminated = true;
            progress.terminalEventSeen = true;
        }
        return "";
    }

    private static String parseGoogleStream(
        String data,
        StreamProgress progress,
        boolean strictStop
    ) throws Exception {
        JSONObject event = new JSONObject(data);
        if (event.has("error") && !event.isNull("error")) {
            Object error = event.get("error");
            String message = error instanceof JSONObject
                ? jsonString((JSONObject) error, "message", error.toString())
                : String.valueOf(error);
            throw new IllegalArgumentException("provider stream error: " + message);
        }
        if (googleBlocked(event)) {
            progress.stopReason = "content_filter";
            progress.terminalEventSeen = true;
            progress.streamTerminated = true;
            if (strictStop) {
                throw new AbnormalStop("content_filter");
            }
            return "";
        }
        GoogleText extracted = googleText(event);
        if (!extracted.stopReason.isEmpty()) {
            progress.stopReason = extracted.stopReason;
            progress.terminalEventSeen = true;
            progress.streamTerminated = true;
            if (strictStop && "content_filter".equals(extracted.stopReason)) {
                throw new AbnormalStop("content_filter");
            }
        }
        if (!extracted.text.isEmpty()) {
            progress.sawText = true;
        }
        return extracted.text;
    }

    private static String responsesStop(String status, JSONObject response) {
        if ("completed".equals(status) || status.isEmpty()) {
            return "completed".equals(status) ? "stop" : "";
        }
        if ("incomplete".equals(status)) {
            JSONObject details = response.optJSONObject("incomplete_details");
            String reason = jsonString(details, "reason", "");
            if ("max_output_tokens".equals(reason)) {
                return "length";
            }
            if ("content_filter".equals(reason)) {
                return "content_filter";
            }
            return reason.isEmpty() ? "incomplete" : reason;
        }
        return status;
    }

    private static final class RefusalText {
        private final String text;
        private final boolean refusal;

        private RefusalText(String text, boolean refusal) {
            this.text = text;
            this.refusal = refusal;
        }
    }

    private static RefusalText responsesText(JSONObject response) {
        StringBuilder text = new StringBuilder();
        boolean refusal = false;
        JSONArray output = response.optJSONArray("output");
        if (output != null) {
            for (int index = 0; index < output.length(); index++) {
                JSONObject item = output.optJSONObject(index);
                if (item == null || !"message".equals(jsonString(item, "type", ""))) {
                    continue;
                }
                Object content = item.opt("content");
                if (content instanceof String) {
                    text.append((String) content);
                    continue;
                }
                if (!(content instanceof JSONArray)) {
                    continue;
                }
                JSONArray parts = (JSONArray) content;
                for (int partIndex = 0; partIndex < parts.length(); partIndex++) {
                    JSONObject part = parts.optJSONObject(partIndex);
                    if (part == null) {
                        continue;
                    }
                    String type = jsonString(part, "type", "");
                    if ("output_text".equals(type)) {
                        text.append(jsonString(part, "text", ""));
                    } else if ("refusal".equals(type)) {
                        String refused = jsonString(part, "refusal", "");
                        if (!refused.isEmpty()) {
                            refusal = true;
                        }
                    }
                }
            }
        }
        if (text.length() == 0 && response.opt("output_text") instanceof String) {
            text.append(jsonString(response, "output_text", ""));
        }
        return new RefusalText(text.toString(), refusal);
    }

    private static final class GoogleText {
        private final String text;
        private final String stopReason;

        private GoogleText(String text, String stopReason) {
            this.text = text;
            this.stopReason = stopReason;
        }
    }

    private static GoogleText googleText(JSONObject response) throws Exception {
        JSONArray candidates = response.optJSONArray("candidates");
        if (candidates == null || candidates.length() == 0) {
            return new GoogleText("", "");
        }
        JSONObject candidate = candidates.optJSONObject(0);
        if (candidate == null) {
            return new GoogleText("", "");
        }
        StringBuilder text = new StringBuilder();
        JSONObject content = candidate.optJSONObject("content");
        JSONArray parts = content == null ? null : content.optJSONArray("parts");
        if (parts != null) {
            for (int index = 0; index < parts.length(); index++) {
                JSONObject part = parts.optJSONObject(index);
                if (part == null || part.optBoolean("thought", false)) {
                    continue;
                }
                Object value = part.opt("text");
                if (value instanceof String) {
                    text.append((String) value);
                }
            }
        }
        return new GoogleText(text.toString(), mapGoogleStop(jsonString(candidate, "finishReason", "")));
    }

    private static boolean googleBlocked(JSONObject response) {
        JSONObject feedback = response.optJSONObject("promptFeedback");
        return !jsonString(feedback, "blockReason", "").isEmpty();
    }

    private static String mapGoogleStop(String finishReason) {
        if (finishReason == null || finishReason.isEmpty()) {
            return "";
        }
        if ("STOP".equals(finishReason) || "stop".equals(finishReason)) {
            return "stop";
        }
        if ("FINISH_REASON_UNSPECIFIED".equals(finishReason)) {
            return "";
        }
        if ("MAX_TOKENS".equals(finishReason)) {
            return "length";
        }
        if ("SAFETY".equals(finishReason)
            || "BLOCKLIST".equals(finishReason)
            || "PROHIBITED_CONTENT".equals(finishReason)
            || "RECITATION".equals(finishReason)
            || "SPII".equals(finishReason)) {
            return "content_filter";
        }
        return finishReason;
    }

    private static String removeQueryParam(String url, String name) {
        int query = url.indexOf('?');
        if (query < 0) {
            return url;
        }
        String base = url.substring(0, query);
        StringBuilder kept = new StringBuilder();
        for (String part : url.substring(query + 1).split("&")) {
            if (part.isEmpty()) {
                continue;
            }
            String key = part;
            int eq = part.indexOf('=');
            if (eq >= 0) {
                key = part.substring(0, eq);
            }
            if (name.equals(key)) {
                continue;
            }
            if (kept.length() > 0) {
                kept.append('&');
            }
            kept.append(part);
        }
        return kept.length() == 0 ? base : base + "?" + kept;
    }

    private static String stripTrailingSlashes(String value) {
        String result = value;
        while (result.endsWith("/")) {
            result = result.substring(0, result.length() - 1);
        }
        return result;
    }
}
