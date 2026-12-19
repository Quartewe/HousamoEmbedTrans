package com.quarty.housamoembedtrans.provider;

import org.junit.Test;

import java.util.Map;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

public class ProviderSessionTest {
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
        assertEquals("HousamoEmbedTrans/1.2.3", ProviderSession.userAgent("1.2.3"));
        assertEquals("HousamoEmbedTrans/1.0", ProviderSession.userAgent("  "));
        assertEquals("HousamoEmbedTrans/1.0", ProviderSession.userAgent(null));
    }

    @Test
    public void translationRetriesRepairsAndContinuationsShareOneId() {
        String first = ProviderSession.idFor(ProviderSession.translationTask("job-7"));
        String retry = ProviderSession.idFor(ProviderSession.translationTask("job-7"));
        String repair = ProviderSession.idFor(ProviderSession.translationTask(" job-7 "));
        assertEquals(first, retry);
        assertEquals(first, repair);
        assertTrue(first.startsWith("het_"));
        assertEquals(4 + 32, first.length());
    }

    @Test
    public void anotherTaskAndASummaryDoNotShareTheTranslationId() {
        String translation = ProviderSession.idFor(ProviderSession.translationTask("job-7"));
        String other = ProviderSession.idFor(ProviderSession.translationTask("job-8"));
        String summary = ProviderSession.idFor(ProviderSession.summaryTask("job-7"));
        assertFalse(translation.equals(other));
        assertFalse(translation.equals(summary));
    }

    @Test
    public void sessionIdIsStableForTheSameScope() {
        String scope = ProviderSession.translationTask("same");
        assertEquals(ProviderSession.idFor(scope), ProviderSession.idFor(scope));
    }

    @Test
    public void autoDetectsGoGenerationPathsAndNotLookalikes() {
        assertTrue(ProviderSession.isGoEndpoint(CHAT));
        assertTrue(ProviderSession.isGoEndpoint(RESPONSES));
        assertTrue(ProviderSession.isGoEndpoint(MESSAGES));
        assertTrue(ProviderSession.isGoEndpoint(GEMINI));
        assertTrue(ProviderSession.isGoEndpoint(
            "https://api.opencode.ai/inference/go/v1/chat/completions"
        ));
        assertTrue(ProviderSession.isGoEndpoint("http://opencode.ai./zen/go"));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://opencode.ai/inference/google/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://opencode.ai/prefix/zen/go/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://opencode.ai/inference/goose/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://opencode.ai/go/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://api.openai.com/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint(
            "https://example.com/inference/go/v1/chat/completions"
        ));
        assertFalse(ProviderSession.isGoEndpoint("not a url"));
    }

    @Test
    public void generationRequestsToGoEndpointsSendTheSessionHeader() {
        String header = ProviderSession.sessionHeader(
            ProviderSession.KIND_GENERATION,
            CHAT,
            ProviderSession.translationTask("job-7")
        );
        assertEquals(
            ProviderSession.idFor(ProviderSession.translationTask("job-7")),
            header
        );
        assertNull(ProviderSession.sessionHeader(
            ProviderSession.KIND_GENERATION,
            "https://api.openai.com/v1/chat/completions",
            ProviderSession.translationTask("job-7")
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
        String scope = ProviderSession.translationTask("job-7");
        assertTrue(ProviderSession.isCommandCodeEndpoint(
            "https://api.commandcode.ai/provider/v1/chat/completions"
        ));
        // Only the documented Command Code host is matched, not third-party relays.
        assertFalse(ProviderSession.isCommandCodeEndpoint(
            "https://relay.example.com/provider/v1/chat/completions"
        ));

        Map<String, String> commandCode = TranslationApiClient.generationHeaderMap(
            config,
            false,
            "https://api.commandcode.ai/provider/v1/chat/completions",
            scope
        );
        assertEquals(ProviderSession.idFor(scope),
            commandCode.get(ProviderSession.COMMAND_CODE_HEADER));
        assertFalse(commandCode.containsKey(ProviderSession.HEADER));

        Map<String, String> openCode = TranslationApiClient.generationHeaderMap(
            config,
            false,
            CHAT,
            scope
        );
        assertEquals(ProviderSession.idFor(scope), openCode.get(ProviderSession.HEADER));
        assertFalse(openCode.containsKey(ProviderSession.COMMAND_CODE_HEADER));
    }

    @Test
    public void modelListDecisionAndEmbeddingDoNotSendTheSessionHeader() {
        assertNull(ProviderSession.sessionHeader(
            ProviderSession.KIND_MODELS,
            MODELS,
            ProviderSession.translationTask("job-7")
        ));
        assertNull(ProviderSession.sessionHeader(
            "decision",
            "https://opencode.ai/inference/go/systemone/v1/systemone",
            ProviderSession.translationTask("job-7")
        ));
        assertNull(ProviderSession.sessionHeader(
            "embedding",
            "https://opencode.ai/inference/go/openai/v1/embeddings",
            ProviderSession.translationTask("job-7")
        ));
    }

}
