package com.quarty.housamoembedtrans.provider;

import org.json.JSONObject;
import org.junit.Test;

import java.util.HashSet;
import java.util.List;
import java.util.Set;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNull;
import static org.junit.Assert.assertTrue;

public class ProviderPresetTest {
    @Test
    public void catalogCoversThePasteKeyProviders() {
        List<ProviderPreset> presets = ProviderCatalog.all();
        assertEquals(38, presets.size());
        Set<String> ids = new HashSet<>();
        for (ProviderPreset preset : presets) {
            assertTrue(preset.id, ids.add(preset.id));
            assertFalse(preset.name.isEmpty());
            assertFalse(preset.baseUrl.isEmpty());
            assertFalse(preset.defaultModel.isEmpty());
            assertTrue(ProviderWire.isKnownProtocol(preset.protocol));
        }
        assertNull(ProviderCatalog.find(""));
        assertNull(ProviderCatalog.find("custom"));
        assertNull(ProviderCatalog.find("amazon-bedrock"));
        assertNull(ProviderCatalog.find("google-vertex"));
        assertNull(ProviderCatalog.find("openai-codex"));
        assertNull(ProviderCatalog.find("typesafe"));
        assertNull(ProviderCatalog.find("radius"));
    }

    @Test
    public void officialPresetsFillProtocolUrlAndAuth() {
        ProviderPreset openai = ProviderCatalog.find("openai");
        assertEquals(ProviderWire.OPENAI_RESPONSES, openai.protocol);
        assertEquals("https://api.openai.com/v1", openai.baseUrl);
        assertEquals("gpt-6-luna", openai.defaultModel);
        assertNull(openai.authStyle);

        ProviderPreset anthropic = ProviderCatalog.find("anthropic");
        assertEquals(ProviderWire.ANTHROPIC, anthropic.protocol);
        assertEquals("https://api.anthropic.com", anthropic.baseUrl);
        assertEquals("claude-fable-5-2", anthropic.defaultModel);

        ProviderPreset google = ProviderCatalog.find("google");
        assertEquals(ProviderWire.GOOGLE, google.protocol);
        assertEquals("https://generativelanguage.googleapis.com/v1beta", google.baseUrl);

        ProviderPreset deepseek = ProviderCatalog.find("deepseek");
        assertEquals("https://api.deepseek.com", deepseek.baseUrl);
        assertEquals("deepseek-v4-pro", deepseek.defaultModel);
        assertEquals(ProviderWire.OPENAI, deepseek.protocol);

        assertEquals(
            "https://api.minimax.io/anthropic",
            ProviderCatalog.find("minimax").baseUrl
        );
        assertEquals(
            "https://api.minimaxi.com/anthropic",
            ProviderCatalog.find("minimax-cn").baseUrl
        );
        assertEquals(
            "https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1",
            ProviderCatalog.find("qwen-token-plan-individual-cn").baseUrl
        );
        assertEquals(
            "https://opencode.ai/inference/go/v1",
            ProviderCatalog.find("opencode-go").baseUrl
        );
        assertEquals(ProviderWire.OPENAI, ProviderCatalog.find("opencode-go").protocol);
        assertEquals(
            "https://opencode.ai/inference/openai/v1",
            ProviderCatalog.find("opencode").baseUrl
        );
    }

    @Test
    public void extraFieldsAndHeadersArePresetSpecific() throws Exception {
        ProviderPreset azure = ProviderCatalog.find("azure");
        assertEquals(ProviderWire.AUTH_API_KEY, azure.authStyle);
        assertTrue(azure.needsField(ProviderCatalog.FIELD_RESOURCE));
        JSONObject fields = new JSONObject().put("resource", "het-east");
        assertEquals(
            "https://het-east.openai.azure.com/openai/v1",
            ProviderCatalog.resolveBaseUrl("azure", azure.baseUrl, fields)
        );

        ProviderPreset gateway = ProviderCatalog.find("cloudflare-ai-gateway");
        assertEquals(ProviderWire.AUTH_CF_AIG, gateway.authStyle);
        assertTrue(gateway.needsField(ProviderCatalog.FIELD_ACCOUNT));
        assertTrue(gateway.needsField(ProviderCatalog.FIELD_GATEWAY));
        JSONObject cloudflare = new JSONObject()
            .put("account", "acct")
            .put("gateway", "gw");
        assertEquals(
            "https://gateway.ai.cloudflare.com/v1/acct/gw/compat",
            ProviderCatalog.resolveBaseUrl("cloudflare-ai-gateway", gateway.baseUrl, cloudflare)
        );

        ProviderPreset copilot = ProviderCatalog.find("github-copilot");
        assertEquals("GitHubCopilotChat/0.35.0", copilot.headers.get("User-Agent"));
        assertEquals("vscode-chat", copilot.headers.get("Copilot-Integration-Id"));
        assertEquals("3600", ProviderCatalog.find("nvidia").headers.get("NVCF-POLL-SECONDS"));

        java.util.Map<String, String> headers = ProviderWire.generationHeaders(
            copilot.protocol,
            "token",
            "HousamoEmbedTrans/1.0",
            false,
            copilot.authStyle,
            copilot.headers
        );
        assertEquals("Bearer token", headers.get("Authorization"));
        assertEquals("GitHubCopilotChat/0.35.0", headers.get("User-Agent"));
        assertEquals("vscode/1.107.0", headers.get("Editor-Version"));
    }

    @Test
    public void rewrittenUrlsStayAndMissingFieldsFail() throws Exception {
        assertEquals(
            "https://proxy.example/v1",
            ProviderCatalog.resolveBaseUrl(
                "openai",
                "https://proxy.example/v1",
                new JSONObject()
            )
        );
        try {
            ProviderCatalog.resolveBaseUrl(
                "azure",
                "https://{resource}.openai.azure.com/openai/v1",
                new JSONObject()
            );
        } catch (ProviderCatalog.PlaceholderException expected) {
            assertEquals("resource", expected.field);
            return;
        }
        throw new AssertionError("empty Azure resource was accepted");
    }

    @Test
    public void anUnknownPlaceholderReportsNoField() throws Exception {
        try {
            ProviderCatalog.resolveBaseUrl(
                "custom",
                "https://proxy.example/{tenant}/v1",
                new JSONObject()
            );
        } catch (ProviderCatalog.PlaceholderException expected) {
            assertNull(expected.field);
            return;
        }
        throw new AssertionError("an unknown placeholder was accepted");
    }

    @Test
    public void emptyUrlWithMissingPresetPlaceholderAndJsonNullFail() throws Exception {
        try {
            ProviderCatalog.resolveBaseUrl("azure", "", new JSONObject());
            throw new AssertionError("blank Azure URL without resource was accepted");
        } catch (ProviderCatalog.PlaceholderException expected) {
            assertEquals("resource", expected.field);
        }

        JSONObject nullResource = new JSONObject().put("resource", JSONObject.NULL);
        try {
            ProviderCatalog.resolveBaseUrl("azure", "", nullResource);
            throw new AssertionError("null Azure resource was accepted");
        } catch (ProviderCatalog.PlaceholderException expected) {
            assertEquals("resource", expected.field);
        }
    }

    @Test
    public void presetFieldsKeepJsonNullAbsentThroughFormRoundTrip() throws Exception {
        JSONObject saved = new JSONObject("{\"resource\":null}");
        String text = ProviderCatalog.presetFieldText(saved.opt("resource"));
        assertEquals("", text);
        assertEquals("", ProviderCatalog.presetFieldText(saved.opt("missing")));
        assertEquals("null", ProviderCatalog.presetFieldText("null"));
        assertEquals("east", ProviderCatalog.presetFieldText(" east "));

        JSONObject form = new JSONObject().put("resource", text);
        try {
            ProviderCatalog.resolveBaseUrl("azure", "", form);
            throw new AssertionError("the form accepted a missing Azure resource");
        } catch (ProviderCatalog.PlaceholderException expected) {
            assertEquals("resource", expected.field);
        }
    }

    @Test
    public void keyStaysBoundToDeepSeekAfterSwitchingToCustomThenClearingUrl() {
        ProviderPreset preset = ProviderCatalog.find("deepseek");
        String keyHost = ProviderCatalog.effectiveHost(
            preset.protocol, preset.id, preset.baseUrl, null
        );
        String customHost = ProviderCatalog.effectiveHost(
            preset.protocol, ProviderCatalog.CUSTOM, preset.baseUrl, null
        );
        assertFalse(ProviderCatalog.shouldClearApiKey(keyHost, customHost));

        String defaultHost = ProviderCatalog.effectiveHost(
            preset.protocol, ProviderCatalog.CUSTOM, "", null
        );
        assertEquals("api.openai.com", defaultHost);
        assertTrue(ProviderCatalog.shouldClearApiKey(keyHost, defaultHost));

        String editedPath = ProviderCatalog.effectiveHost(
            preset.protocol, ProviderCatalog.CUSTOM, "https://API.DEEPSEEK.COM/v1", null
        );
        assertFalse(ProviderCatalog.shouldClearApiKey(keyHost, editedPath));
    }

    @Test
    public void editingAzureResourceChangesKeyHostWithoutChangingTemplate() throws Exception {
        ProviderPreset azure = ProviderCatalog.find("azure");
        JSONObject fields = new JSONObject().put("resource", "east");
        String keyHost = ProviderCatalog.effectiveHost(
            azure.protocol, azure.id, azure.baseUrl, fields
        );
        fields.put("resource", "west");
        String updatedHost = ProviderCatalog.effectiveHost(
            azure.protocol, azure.id, azure.baseUrl, fields
        );
        assertEquals("west.openai.azure.com", updatedHost);
        assertTrue(ProviderCatalog.shouldClearApiKey(keyHost, updatedHost));
        assertFalse(ProviderCatalog.shouldClearApiKey(updatedHost, updatedHost));
    }

    @Test
    public void effectiveHostTracksDefaultsAndCredentialChanges() throws Exception {
        String customOpenAi = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI,
            ProviderCatalog.CUSTOM,
            "",
            new JSONObject()
        );
        String customGoogle = ProviderCatalog.effectiveHost(
            ProviderWire.GOOGLE,
            ProviderCatalog.CUSTOM,
            "",
            new JSONObject()
        );
        String openAiPreset = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI_RESPONSES,
            "openai",
            ProviderCatalog.find("openai").baseUrl,
            new JSONObject()
        );
        String deepSeekEmptyUrl = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI,
            "deepseek",
            "",
            new JSONObject()
        );
        String customProxyOpenAi = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI,
            ProviderCatalog.CUSTOM,
            "https://proxy.example/v1",
            new JSONObject()
        );
        String customProxyGoogle = ProviderCatalog.effectiveHost(
            ProviderWire.GOOGLE,
            ProviderCatalog.CUSTOM,
            "https://proxy.example/v1",
            new JSONObject()
        );
        JSONObject azureFields = new JSONObject().put("resource", "het-east");
        String azureNamed = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI_RESPONSES,
            "azure",
            ProviderCatalog.find("azure").baseUrl,
            azureFields
        );
        String azureEmptyField = ProviderCatalog.effectiveHost(
            ProviderWire.OPENAI_RESPONSES,
            "azure",
            ProviderCatalog.find("azure").baseUrl,
            new JSONObject()
        );

        assertEquals("api.openai.com", customOpenAi);
        assertEquals("generativelanguage.googleapis.com", customGoogle);
        assertEquals("api.openai.com", openAiPreset);
        assertEquals("api.deepseek.com", deepSeekEmptyUrl);
        assertEquals("het-east.openai.azure.com", azureNamed);
        assertEquals("provider.openai.azure.com", azureEmptyField);

        assertTrue(ProviderCatalog.shouldClearApiKey(customOpenAi, customGoogle));
        assertTrue(ProviderCatalog.shouldClearApiKey(deepSeekEmptyUrl, customOpenAi));
        assertTrue(ProviderCatalog.shouldClearApiKey(azureEmptyField, customGoogle));
        assertTrue(ProviderCatalog.shouldClearApiKey(null, customOpenAi));
        assertFalse(ProviderCatalog.shouldClearApiKey(customOpenAi, openAiPreset));
        assertFalse(ProviderCatalog.shouldClearApiKey(customProxyOpenAi, customProxyGoogle));
        assertFalse(ProviderCatalog.shouldClearApiKey(azureNamed, azureNamed));
    }
}
