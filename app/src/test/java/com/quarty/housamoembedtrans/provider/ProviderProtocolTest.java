package com.quarty.housamoembedtrans.provider;

import org.json.JSONArray;
import org.json.JSONObject;
import org.junit.Test;

import java.util.ArrayList;
import java.util.List;
import java.util.Map;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

/** Host tests for the Pi chat protocols used by provider presets. */
public class ProviderProtocolTest {
    private static final String UA = "HousamoEmbedTrans/1.0";

    @Test
    public void openAiChatBodyStaysOnCompletionsFields() throws Exception {
        JSONObject body = chat(ProviderWire.OPENAI, false, true, 128);
        assertEquals("demo", body.getString("model"));
        assertEquals(128, body.getInt("max_tokens"));
        assertTrue(body.getBoolean("stream"));
        assertEquals("low", body.getString("reasoning_effort"));
        assertFalse(body.has("max_output_tokens"));
        assertFalse(body.has("input"));
        assertFalse(body.has("store"));
        JSONArray messages = body.getJSONArray("messages");
        assertEquals("system", messages.getJSONObject(0).getString("role"));
        assertEquals("rules", messages.getJSONObject(0).getString("content"));
        assertEquals("user", messages.getJSONObject(1).getString("role"));
        assertEquals("scene", messages.getJSONObject(1).getString("content"));
    }

    @Test
    public void openAiChatOmitsThinkingAndMaxTokensWhenUnset() throws Exception {
        JSONObject body = ProviderWire.buildChatBody(
            ProviderWire.OPENAI, "demo", "rules", "scene",
            false, Boolean.FALSE, null, false, "low", 0
        );
        assertFalse(body.has("reasoning_effort"));
        assertFalse(body.has("max_tokens"));
        assertFalse(body.getBoolean("stream"));
    }

    @Test
    public void responsesBodyUsesInputAndOutputLimit() throws Exception {
        JSONObject body = chat(ProviderWire.OPENAI_RESPONSES, false, true, 4);
        assertEquals(16, body.getInt("max_output_tokens"));
        assertFalse(body.getBoolean("store"));
        assertTrue(body.getBoolean("stream"));
        assertEquals("low", body.getJSONObject("reasoning").getString("effort"));
        assertFalse(body.has("messages"));
        assertFalse(body.has("max_tokens"));
        JSONArray input = body.getJSONArray("input");
        assertEquals("developer", input.getJSONObject(0).getString("role"));
        assertEquals("rules", input.getJSONObject(0).getString("content"));
        JSONObject user = input.getJSONObject(1);
        assertEquals("user", user.getString("role"));
        assertEquals(
            "scene",
            user.getJSONArray("content").getJSONObject(0).getString("text")
        );
        assertEquals("input_text", user.getJSONArray("content").getJSONObject(0).getString("type"));
    }

    @Test
    public void responsesWithoutThinkingUsesSystemRole() throws Exception {
        JSONObject body = chat(ProviderWire.OPENAI_RESPONSES, false, false, 32);
        assertEquals("system", body.getJSONArray("input").getJSONObject(0).getString("role"));
        assertFalse(body.has("reasoning"));
        assertEquals(32, body.getInt("max_output_tokens"));
    }

    @Test
    public void mergedSystemPromptDropsTheSystemRole() throws Exception {
        JSONObject responses = chat(ProviderWire.OPENAI_RESPONSES, true, false, 32);
        JSONArray input = responses.getJSONArray("input");
        assertEquals(1, input.length());
        assertEquals("user", input.getJSONObject(0).getString("role"));
        assertTrue(input.getJSONObject(0).getJSONArray("content").getJSONObject(0)
            .getString("text").contains("<instructions>\nrules"));

        JSONObject openAi = chat(ProviderWire.OPENAI, true, false, 32);
        assertEquals(1, openAi.getJSONArray("messages").length());
        assertEquals("user", openAi.getJSONArray("messages").getJSONObject(0).getString("role"));

        JSONObject anthropic = chat(ProviderWire.ANTHROPIC, true, true, 64);
        assertFalse(anthropic.has("system"));
        assertEquals(64, anthropic.getInt("max_tokens"));
        assertEquals(2048, anthropic.getJSONObject("thinking").getInt("budget_tokens"));

        JSONObject gemini = chat(ProviderWire.GOOGLE, true, false, 64);
        assertFalse(gemini.has("systemInstruction"));
        assertTrue(gemini.getJSONArray("contents").getJSONObject(0)
            .getJSONArray("parts").getJSONObject(0).getString("text").contains("rules"));
    }

    @Test
    public void anthropicBodyKeepsMessagesShape() throws Exception {
        JSONObject body = chat(ProviderWire.ANTHROPIC, false, false, 64);
        assertEquals("rules", body.getString("system"));
        assertEquals("scene", body.getJSONArray("messages").getJSONObject(0).getString("content"));
        assertFalse(body.has("stream"));
        assertFalse(body.has("thinking"));
    }

    @Test
    public void geminiUsesBudgetOrLevelByModelGeneration() throws Exception {
        JSONObject older = ProviderWire.buildChatBody(
            ProviderWire.GOOGLE, "gemini-2.5-flash", "rules", "scene",
            false, null, 100, true, "low", 2048
        );
        assertEquals(
            2048,
            older.getJSONObject("generationConfig")
                .getJSONObject("thinkingConfig")
                .getInt("thinkingBudget")
        );
        assertEquals(100, older.getJSONObject("generationConfig").getInt("maxOutputTokens"));
        assertFalse(older.has("stream"));

        JSONObject newer = ProviderWire.buildChatBody(
            ProviderWire.GOOGLE, "vendor-gemini-4-argon", "rules", "scene",
            false, null, 100, true, "xhigh", 16384
        );
        assertEquals(
            "HIGH",
            newer.getJSONObject("generationConfig")
                .getJSONObject("thinkingConfig")
                .getString("thinkingLevel")
        );
    }

    @Test
    public void endpointsKeepExistingOpenAiAndAnthropicPaths() {
        assertEquals(
            "https://api.openai.com/v1/chat/completions",
            ProviderWire.resolveGenerationEndpoint(ProviderWire.OPENAI, "", "m", true)
        );
        assertEquals(
            "https://relay.example/v1/chat/completions",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI, "https://relay.example/v1", "m", true
            )
        );
        assertEquals(
            "https://relay.example/v1/chat/completions",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI,
                "https://relay.example/v1/chat/completions",
                "m",
                false
            )
        );
        assertEquals(
            "https://api.anthropic.com/v1/messages",
            ProviderWire.resolveGenerationEndpoint(ProviderWire.ANTHROPIC, "", "m", true)
        );
        assertEquals(
            "https://gateway.example/anthropic/v1/messages",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.ANTHROPIC, "https://gateway.example/anthropic", "m", true
            )
        );
        assertEquals(
            "https://gateway.example/v1/messages",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.ANTHROPIC, "https://gateway.example/v1/messages", "m", true
            )
        );
    }

    @Test
    public void responsesAndGeminiEndpoints() {
        assertEquals(
            "https://api.openai.com/v1/responses",
            ProviderWire.resolveGenerationEndpoint(ProviderWire.OPENAI_RESPONSES, "", "m", true)
        );
        assertEquals(
            "https://relay.example/v1/responses",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI_RESPONSES,
                "https://relay.example/v1/chat/completions",
                "m",
                true
            )
        );
        assertEquals(
            "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:generateContent",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.GOOGLE, "", "models/gemini-2.0-flash", false
            )
        );
        assertEquals(
            "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.0-flash:streamGenerateContent?alt=sse",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.GOOGLE, "", "gemini-2.0-flash", true
            )
        );
        assertEquals(
            "https://opencode.ai/inference/go/google/v1beta/models/gemini-3-flash:generateContent",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.GOOGLE,
                "https://opencode.ai/inference/go/google/v1beta",
                "gemini-3-flash",
                false
            )
        );
        assertEquals(
            "https://relay.example/v1beta/models/gemini-2.0-pro:generateContent",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.GOOGLE,
                "https://relay.example/v1beta/models/gemini-1.5-flash:generateContent",
                "models/gemini-2.0-pro",
                false
            )
        );
        assertEquals(
            "https://api.z.ai/api/coding/paas/v4/chat/completions",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI,
                "https://api.z.ai/api/coding/paas/v4",
                "glm-5.2",
                false
            )
        );
        assertEquals(
            "https://api.z.ai/api/coding/paas/v4/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI, "https://api.z.ai/api/coding/paas/v4"
            )
        );
        assertEquals(
            "https://gateway.ai.cloudflare.com/v1/acct/gw/compat/chat/completions",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI,
                "https://gateway.ai.cloudflare.com/v1/acct/gw/compat",
                "workers-ai/@cf/meta/llama",
                false
            )
        );
        assertEquals(
            "https://gateway.ai.cloudflare.com/v1/acct/gw/compat/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI,
                "https://gateway.ai.cloudflare.com/v1/acct/gw/compat"
            )
        );
        assertEquals(
            "https://api.individual.githubcopilot.com/responses",
            ProviderWire.resolveGenerationEndpoint(
                ProviderWire.OPENAI_RESPONSES,
                "https://api.individual.githubcopilot.com",
                "gpt-6-luna",
                false
            )
        );
        assertEquals(
            "https://api.individual.githubcopilot.com/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI_RESPONSES,
                "https://api.individual.githubcopilot.com"
            )
        );
    }

    @Test
    public void modelListsFollowTheProtocolAndGoPublishesOneList() throws Exception {
        assertEquals(
            "https://api.openai.com/v1/models",
            ProviderWire.resolveModelsEndpoint(ProviderWire.OPENAI, "")
        );
        assertEquals(
            "https://api.openai.com/v1/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI_RESPONSES, "https://api.openai.com/v1/responses"
            )
        );
        assertEquals(
            "https://api.anthropic.com/v1/models",
            ProviderWire.resolveModelsEndpoint(ProviderWire.ANTHROPIC, "")
        );
        assertEquals(
            "https://generativelanguage.googleapis.com/v1beta/models",
            ProviderWire.resolveModelsEndpoint(ProviderWire.GOOGLE, "")
        );
        assertEquals(
            "https://opencode.ai/inference/go/v1/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI, "https://opencode.ai/inference/go/v1"
            )
        );
        assertEquals(
            "https://opencode.ai/zen/go/v1/models",
            ProviderWire.resolveModelsEndpoint(
                ProviderWire.OPENAI, "https://opencode.ai/zen/go/v1/chat/completions"
            )
        );
        List<String> openAi = ProviderWire.parseModelIds(
            "{\"data\":[{\"id\":\"a\"},{\"id\":\"a\"},{\"id\":\"b\"}]}"
        );
        assertEquals(List.of("a", "b"), openAi);
        List<String> gemini = ProviderWire.parseModelIds(
            "{\"models\":[{\"name\":\"models/gemini-2.0-flash\"}]}"
        );
        assertEquals(List.of("gemini-2.0-flash"), gemini);
    }

    @Test
    public void modelListKeepsOnlyTextGenerationModels() throws Exception {
        // Chat models share no single type: Anthropic says "model", OpenCode "chat", Vercel AI
        // Gateway "language", and OpenRouter sends no type, so only known non-chat types go.
        for (String chatType : new String[] {"", "chat", "model", "language", "evaluation"}) {
            assertEquals(
                "type=" + chatType,
                List.of("keep"),
                ProviderWire.parseModelIds(catalog(chatType, "keep"), ProviderWire.OPENAI)
            );
        }
        // Types observed in the OpenCode and Vercel AI Gateway model catalogs.
        for (String otherType : new String[] {
            "decision", "embedding", "image", "video", "speech", "transcription", "realtime", "reranking"
        }) {
            assertTrue(
                "type=" + otherType,
                ProviderWire.parseModelListPage(catalog(otherType, "drop"), ProviderWire.OPENAI)
                    .isEmpty()
            );
        }
    }

    @Test
    public void geminiModelListFollowsPageTokens() throws Exception {
        String models = "https://generativelanguage.googleapis.com/v1beta/models";
        assertEquals(
            models + "?pageToken=a%20b%2B%2F%3D",
            TranslationApiClient.modelListPageEndpoint(models, "a b+/=")
        );
        JSONObject lastPage = new JSONObject()
            .put("models", new JSONArray())
            .put("nextPageToken", JSONObject.NULL);
        assertEquals("", ProviderWire.nextModelPageToken(lastPage.toString()));
        assertEquals("", ProviderWire.nextModelPageToken("{\"models\":[]}"));
        assertTrue(
            ProviderWire.parseModelListPage(lastPage.toString(), ProviderWire.GOOGLE).isEmpty()
        );
    }

    @Test
    public void completeAndStreamParsers() throws Exception {
        ProviderWire.ParsedText openAi = ProviderWire.parseComplete(
            ProviderWire.OPENAI,
            new JSONObject("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"hi\"}}]}"),
            false
        );
        assertEquals("hi", openAi.text);
        assertEquals("stop", openAi.stopReason);

        ProviderWire.ParsedText responses = ProviderWire.parseComplete(
            ProviderWire.OPENAI_RESPONSES,
            new JSONObject("{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"yo\"}]}]}"),
            false
        );
        assertEquals("yo", responses.text);
        assertEquals("stop", responses.stopReason);
        assertTrue(ProviderWire.isNormalStop(ProviderWire.OPENAI_RESPONSES, responses.stopReason));

        ProviderWire.ParsedText gemini = ProviderWire.parseComplete(
            ProviderWire.GOOGLE,
            new JSONObject("{\"candidates\":[{\"finishReason\":\"STOP\",\"content\":{\"parts\":[{\"thought\":true,\"text\":\"secret\"},{\"text\":\"plain\"}]}}]}"),
            false
        );
        assertEquals("plain", gemini.text);
        assertEquals("stop", gemini.stopReason);

        ProviderWire.StreamProgress progress = new ProviderWire.StreamProgress();
        String delta = ProviderWire.parseStreamEvent(
            ProviderWire.OPENAI_RESPONSES,
            "response.output_text.delta",
            "{\"type\":\"response.output_text.delta\",\"delta\":\"A\"}",
            progress,
            false
        );
        assertEquals("A", delta);
        String again = ProviderWire.parseStreamEvent(
            ProviderWire.OPENAI_RESPONSES,
            "response.completed",
            "{\"type\":\"response.completed\",\"response\":{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"content\":[{\"type\":\"output_text\",\"text\":\"AB\"}]}]}}",
            progress,
            false
        );
        assertEquals("", again);
        assertTrue(progress.terminalEventSeen);
        assertTrue(progress.streamTerminated);
        assertEquals("stop", progress.stopReason);

        ProviderWire.StreamProgress openAiStream = new ProviderWire.StreamProgress();
        ProviderWire.parseStreamEvent(
            ProviderWire.OPENAI, "",
            "{\"choices\":[{\"delta\":{\"content\":\"x\"},\"finish_reason\":\"stop\"}]}",
            openAiStream,
            false
        );
        assertTrue(openAiStream.terminalEventSeen);
        assertFalse(openAiStream.streamTerminated);
        ProviderWire.parseStreamEvent(ProviderWire.OPENAI, "", "[DONE]", openAiStream, false);
        assertTrue(openAiStream.streamTerminated);

        ProviderWire.StreamProgress anthropic = new ProviderWire.StreamProgress();
        assertEquals(
            "t",
            ProviderWire.parseStreamEvent(
                ProviderWire.ANTHROPIC,
                "content_block_delta",
                "{\"type\":\"content_block_delta\",\"delta\":{\"type\":\"text_delta\",\"text\":\"t\"}}",
                anthropic,
                false
            )
        );
        ProviderWire.parseStreamEvent(
            ProviderWire.ANTHROPIC,
            "message_delta",
            "{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"}}",
            anthropic,
            false
        );
        assertFalse(anthropic.terminalEventSeen);
        assertEquals("end_turn", anthropic.stopReason);
        ProviderWire.parseStreamEvent(
            ProviderWire.ANTHROPIC, "message_stop", "{\"type\":\"message_stop\"}", anthropic, false
        );
        assertTrue(anthropic.terminalEventSeen);
        assertTrue(anthropic.streamTerminated);
        assertTrue(ProviderWire.isNormalStop(ProviderWire.ANTHROPIC, anthropic.stopReason));

        ProviderWire.StreamProgress google = new ProviderWire.StreamProgress();
        assertEquals(
            "g",
            ProviderWire.parseStreamEvent(
                ProviderWire.GOOGLE,
                "",
                "{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"g\"}]},\"finishReason\":\"STOP\"}]}",
                google,
                false
            )
        );
        assertTrue(google.streamTerminated);
        assertEquals("stop", google.stopReason);
    }

    @Test
    public void explicitJsonNullValuesRemainAbsent() throws Exception {
        JSONObject candidate = new JSONObject()
            .put("finishReason", JSONObject.NULL)
            .put("content", new JSONObject().put(
                "parts",
                new JSONArray().put(new JSONObject().put("text", "plain"))
            ));
        JSONObject response = new JSONObject()
            .put("promptFeedback", new JSONObject().put("blockReason", JSONObject.NULL))
            .put("candidates", new JSONArray().put(candidate));

        ProviderWire.ParsedText parsed = ProviderWire.parseComplete(
            ProviderWire.GOOGLE,
            response,
            true
        );
        assertEquals("plain", parsed.text);
        assertEquals("", parsed.stopReason);
        candidate.put("finishReason", "FINISH_REASON_UNSPECIFIED");
        assertEquals("", ProviderWire.parseComplete(
            ProviderWire.GOOGLE,
            response,
            true
        ).stopReason);

        ProviderWire.StreamProgress progress = new ProviderWire.StreamProgress();
        assertEquals("", ProviderWire.parseStreamEvent(
            ProviderWire.OPENAI_RESPONSES,
            "response.output_text.delta",
            new JSONObject()
                .put("type", "response.output_text.delta")
                .put("delta", JSONObject.NULL)
                .toString(),
            progress,
            false
        ));
        assertFalse(progress.sawText);
    }

    @Test
    public void responsesDispatchKeepsStreamedTextStateUntilCompletion() throws Exception {
        List<String> emitted = new ArrayList<>();
        TranslationApiClient.StreamListener listener = new TranslationApiClient.StreamListener() {
            @Override
            public void onAttemptStarted(int attemptNumber) { }

            @Override
            public void onTextDelta(String text) {
                emitted.add(text);
            }

            @Override
            public void onStreamCompleted(String stopReason) { }
        };
        TranslationApiClient.ProviderStreamState state =
            new TranslationApiClient.ProviderStreamState();
        String delta = new JSONObject()
            .put("type", "response.output_text.delta")
            .put("delta", "A")
            .toString();
        JSONObject outputText = new JSONObject()
            .put("type", "output_text")
            .put("text", "AB");
        JSONObject message = new JSONObject()
            .put("type", "message")
            .put("content", new JSONArray().put(outputText));
        JSONObject completed = new JSONObject()
            .put("type", "response.completed")
            .put("response", new JSONObject()
                .put("status", "completed")
                .put("output", new JSONArray().put(message)));

        TranslationApiClient.dispatchProviderEvent(
            ProviderWire.OPENAI_RESPONSES,
            "response.output_text.delta",
            delta,
            listener,
            state
        );
        TranslationApiClient.dispatchProviderEvent(
            ProviderWire.OPENAI_RESPONSES,
            "response.completed",
            completed.toString(),
            listener,
            state
        );

        assertEquals(java.util.Collections.singletonList("A"), emitted);
    }

    @Test
    public void authStylesAndExtraHeaders() {
        Map<String, String> openAi = ProviderWire.generationHeaders(
            ProviderWire.OPENAI, "sk-test", UA, false, null, null);
        assertEquals("Bearer sk-test", openAi.get("Authorization"));
        assertEquals(UA, openAi.get("User-Agent"));
        assertFalse(openAi.containsKey("x-api-key"));

        Map<String, String> anthropic = ProviderWire.generationHeaders(
            ProviderWire.ANTHROPIC, "sk-ant", UA, true, null, null);
        assertEquals("sk-ant", anthropic.get("x-api-key"));
        assertEquals("2023-06-01", anthropic.get("anthropic-version"));
        assertEquals("extended-thinking-2025-02-19", anthropic.get("anthropic-beta"));
        assertFalse(anthropic.containsKey("Authorization"));

        Map<String, String> gemini = ProviderWire.modelListHeaders(
            ProviderWire.GOOGLE, "goog", UA, null, null);
        assertEquals("goog", gemini.get("x-goog-api-key"));
        assertFalse(gemini.containsKey("anthropic-beta"));
        Map<String, String> azureModels = ProviderWire.modelListHeaders(
            ProviderWire.OPENAI_RESPONSES, "az", UA, ProviderWire.AUTH_API_KEY, null);
        assertEquals("az", azureModels.get("api-key"));
        assertFalse(azureModels.containsKey("Authorization"));

        Map<String, String> azure = ProviderWire.generationHeaders(
            ProviderWire.OPENAI_RESPONSES, "az", UA, false, ProviderWire.AUTH_API_KEY, null);
        assertEquals("az", azure.get("api-key"));
        assertFalse(azure.containsKey("Authorization"));

        Map<String, String> extra = new java.util.LinkedHashMap<>();
        extra.put("Editor-Version", "vscode/1.107.0");
        extra.put("User-Agent", "GitHubCopilotChat/0.35.0");
        Map<String, String> copilot = ProviderWire.generationHeaders(
            ProviderWire.OPENAI_RESPONSES, "gh", UA, false, ProviderWire.AUTH_BEARER, extra);
        assertEquals("Bearer gh", copilot.get("Authorization"));
        assertEquals("GitHubCopilotChat/0.35.0", copilot.get("User-Agent"));
        assertEquals("vscode/1.107.0", copilot.get("Editor-Version"));

        Map<String, String> gateway = ProviderWire.generationHeaders(
            ProviderWire.OPENAI, "cf", UA, false, ProviderWire.AUTH_CF_AIG, extra);
        assertEquals("Bearer cf", gateway.get("cf-aig-authorization"));
        assertFalse(gateway.containsKey("Authorization"));
        assertFalse(gateway.containsKey("x-api-key"));
    }

    private static JSONObject chat(
        String protocol,
        boolean merge,
        boolean thinking,
        Integer maxTokens
    ) throws Exception {
        Boolean stream = ProviderWire.GOOGLE.equals(protocol) ? null : Boolean.TRUE;
        if (!thinking && ProviderWire.ANTHROPIC.equals(protocol)) {
            stream = null;
        }
        return ProviderWire.buildChatBody(
            protocol,
            "demo",
            "rules",
            "scene",
            merge,
            stream,
            maxTokens,
            thinking,
            "low",
            2048
        );
    }

    private static String catalog(String type, String id) throws Exception {
        JSONObject model = new JSONObject().put("id", id);
        if (!type.isEmpty()) {
            model.put("type", type);
        }
        return new JSONObject().put("data", new JSONArray().put(model)).toString();
    }
}
