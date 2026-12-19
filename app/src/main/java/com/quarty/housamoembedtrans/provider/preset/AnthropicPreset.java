package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class AnthropicPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "anthropic",
        "Anthropic",
        ProviderWire.ANTHROPIC,
        "https://api.anthropic.com",
        "claude-fable-5-2",
        null,
        null
    );

    private AnthropicPreset() {
    }
}
