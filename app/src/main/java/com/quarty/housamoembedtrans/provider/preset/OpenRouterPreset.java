package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class OpenRouterPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "openrouter",
        "OpenRouter",
        ProviderWire.OPENAI,
        "https://openrouter.ai/api/v1",
        "auto",
        null,
        null
    );

    private OpenRouterPreset() {
    }
}
