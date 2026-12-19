package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class VercelAiGatewayPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "vercel-ai-gateway",
        "Vercel AI Gateway",
        ProviderWire.ANTHROPIC,
        "https://ai-gateway.vercel.sh",
        "anthropic/claude-sonnet-4.5",
        null,
        null
    );

    private VercelAiGatewayPreset() {
    }
}
