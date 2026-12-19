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
}
