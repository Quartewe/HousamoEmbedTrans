package com.quarty.housamoembedtrans.provider;

import org.junit.Test;

import java.util.Map;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

public class OpenCodeSessionTest {
    private static final String CHAT =
        "https://opencode.ai/inference/go/v1/chat/completions";
    private static final String RESPONSES =
        "https://opencode.ai/zen/go/v1/responses";
    private static final String MESSAGES =
        "https://opencode.ai/inference/go/v1/messages";
    private static final String GEMINI =
        "https://opencode.ai/zen/go/v1beta/models/kimi-k3:generateContent";
    private static final String MODELS =
        "https://opencode.ai/inference/go/v1/models";

    @Test
    public void userAgentUsesTheAppNameAndVersion() {
        assertEquals("HousamoEmbedTrans/1.2.3", OpenCodeSession.userAgent("1.2.3"));
        assertEquals("HousamoEmbedTrans/1.0", OpenCodeSession.userAgent("  "));
        assertEquals("HousamoEmbedTrans/1.0", OpenCodeSession.userAgent(null));
    }

    @Test
    public void translationRetriesRepairsAndContinuationsShareOneId() {
        String first = OpenCodeSession.idFor(OpenCodeSession.translationTask("job-7"));
        String retry = OpenCodeSession.idFor(OpenCodeSession.translationTask("job-7"));
        String repair = OpenCodeSession.idFor(OpenCodeSession.translationTask(" job-7 "));
        assertEquals(first, retry);
        assertEquals(first, repair);
        assertTrue(first.startsWith("het_"));
        assertEquals(4 + 32, first.length());
    }

    @Test
    public void anotherTaskAndASummaryDoNotShareTheTranslationId() {
        String translation = OpenCodeSession.idFor(OpenCodeSession.translationTask("job-7"));
        String other = OpenCodeSession.idFor(OpenCodeSession.translationTask("job-8"));
        String summary = OpenCodeSession.idFor(OpenCodeSession.summaryTask("job-7"));
        assertFalse(translation.equals(other));
        assertFalse(translation.equals(summary));
    }

    @Test
    public void sessionIdIsStableForTheSameScope() {
        String scope = OpenCodeSession.translationTask("same");
        assertEquals(OpenCodeSession.idFor(scope), OpenCodeSession.idFor(scope));
    }

    @Test
    public void autoDetectsGoGenerationPathsAndNotLookalikes() {
        assertTrue(OpenCodeSession.isGoEndpoint(CHAT));
        assertTrue(OpenCodeSession.isGoEndpoint(RESPONSES));
        assertTrue(OpenCodeSession.isGoEndpoint(MESSAGES));
        assertTrue(OpenCodeSession.isGoEndpoint(GEMINI));
        assertTrue(OpenCodeSession.isGoEndpoint(
            "https://api.opencode.ai/inference/go/v1/chat/completions"
        ));
        assertTrue(OpenCodeSession.isGoEndpoint("http://opencode.ai./zen/go"));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://opencode.ai/inference/google/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://opencode.ai/prefix/zen/go/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://opencode.ai/inference/goose/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://opencode.ai/go/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://api.openai.com/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint(
            "https://example.com/inference/go/v1/chat/completions"
        ));
        assertFalse(OpenCodeSession.isGoEndpoint("not a url"));
    }

    @Test
    public void generationRequestsToGoEndpointsSendTheSessionHeader() {
        String header = OpenCodeSession.sessionHeader(
            OpenCodeSession.KIND_GENERATION,
            CHAT,
            OpenCodeSession.translationTask("job-7")
        );
        assertEquals(
            OpenCodeSession.idFor(OpenCodeSession.translationTask("job-7")),
            header
        );
        assertNull(OpenCodeSession.sessionHeader(
            OpenCodeSession.KIND_GENERATION,
            "https://api.openai.com/v1/chat/completions",
            OpenCodeSession.translationTask("job-7")
        ));
    }

    @Test
    public void generationHeadersUseTheProviderSpecificSessionHeader() throws Exception {
        org.json.JSONObject api = new org.json.JSONObject()
            .put("Protocol", "openai")
            .put("BaseUrl", "https://example.com/v1")
            .put("Model", "demo");
        TranslationConfig config = TranslationConfig.fromUserSettings(
            new org.json.JSONObject().put("TranslationApi", api),
            "secret",
            "rules"
        );
        String scope = OpenCodeSession.translationTask("job-7");
        assertTrue(OpenCodeSession.isCommandCodeEndpoint(
            "https://api.commandcode.ai/provider/v1/chat/completions"
        ));

        Map<String, String> commandCode = TranslationApiClient.generationHeaderMap(
            config,
            false,
            "https://api.commandcode.ai/provider/v1/chat/completions",
            scope
        );
        assertEquals(OpenCodeSession.idFor(scope),
            commandCode.get(OpenCodeSession.COMMAND_CODE_HEADER));
        assertFalse(commandCode.containsKey(OpenCodeSession.HEADER));

        Map<String, String> openCode = TranslationApiClient.generationHeaderMap(
            config,
            false,
            CHAT,
            scope
        );
        assertEquals(OpenCodeSession.idFor(scope), openCode.get(OpenCodeSession.HEADER));
        assertFalse(openCode.containsKey(OpenCodeSession.COMMAND_CODE_HEADER));
    }

    @Test
    public void modelListDecisionAndEmbeddingDoNotSendTheSessionHeader() {
        assertNull(OpenCodeSession.sessionHeader(
            OpenCodeSession.KIND_MODELS,
            MODELS,
            OpenCodeSession.translationTask("job-7")
        ));
        assertNull(OpenCodeSession.sessionHeader(
            "decision",
            "https://opencode.ai/inference/go/systemone/v1/systemone",
            OpenCodeSession.translationTask("job-7")
        ));
        assertNull(OpenCodeSession.sessionHeader(
            "embedding",
            "https://opencode.ai/inference/go/openai/v1/embeddings",
            OpenCodeSession.translationTask("job-7")
        ));
    }

}
