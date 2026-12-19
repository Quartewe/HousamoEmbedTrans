package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class MetaPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "meta",
        "Meta",
        ProviderWire.OPENAI_RESPONSES,
        "https://api.meta.ai/v1",
        "llama-3.3-70b",
        null,
        null
    );

    private MetaPreset() {
    }
}
