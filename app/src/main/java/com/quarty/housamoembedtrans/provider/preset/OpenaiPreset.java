package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class OpenaiPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "openai",
        "OpenAI",
        ProviderWire.OPENAI_RESPONSES,
        "https://api.openai.com/v1",
        "gpt-6-luna",
        null,
        null
    );

    private OpenaiPreset() {
    }
}
