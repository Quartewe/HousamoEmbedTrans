package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class FireworksPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "fireworks",
        "Fireworks",
        ProviderWire.ANTHROPIC,
        "https://api.fireworks.ai/inference",
        "accounts/fireworks/models/qwen3p8-max",
        null,
        null
    );

    private FireworksPreset() {
    }
}
