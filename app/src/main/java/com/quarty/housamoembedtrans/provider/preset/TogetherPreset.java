package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class TogetherPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "together",
        "Together",
        ProviderWire.OPENAI,
        "https://api.together.ai/v1",
        "meta-llama/Llama-3.3-70B-Instruct-Turbo",
        null,
        null
    );

    private TogetherPreset() {
    }
}
