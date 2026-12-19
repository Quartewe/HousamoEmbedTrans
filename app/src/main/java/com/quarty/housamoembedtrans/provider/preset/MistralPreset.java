package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class MistralPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "mistral",
        "Mistral",
        ProviderWire.OPENAI,
        "https://api.mistral.ai",
        "mistral-large-latest",
        null,
        null
    );

    private MistralPreset() {
    }
}
