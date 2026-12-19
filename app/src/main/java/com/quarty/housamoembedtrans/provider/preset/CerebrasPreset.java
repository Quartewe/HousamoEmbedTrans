package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class CerebrasPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "cerebras",
        "Cerebras",
        ProviderWire.OPENAI,
        "https://api.cerebras.ai/v1",
        "llama-3.3-70b",
        null,
        null
    );

    private CerebrasPreset() {
    }
}
