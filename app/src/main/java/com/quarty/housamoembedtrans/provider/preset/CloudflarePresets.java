package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class CloudflarePresets {
    public static final ProviderPreset GATEWAY = new ProviderPreset(
        "cloudflare-ai-gateway",
        "Cloudflare AI Gateway",
        ProviderWire.OPENAI,
        "https://gateway.ai.cloudflare.com/v1/{account}/{gateway}/compat",
        "workers-ai/@cf/meta/llama-3.3-70b-instruct-fp8-fast",
        ProviderWire.AUTH_CF_AIG,
        null,
        "account", "gateway"
    );

    public static final ProviderPreset WORKERS = new ProviderPreset(
        "cloudflare-workers-ai",
        "Cloudflare Workers AI",
        ProviderWire.OPENAI,
        "https://api.cloudflare.com/client/v4/accounts/{account}/ai/v1",
        "@cf/meta/llama-3.3-70b-instruct-fp8-fast",
        null,
        null,
        "account"
    );

    private CloudflarePresets() {
    }
}
