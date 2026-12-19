package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class GroqPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "groq",
        "Groq",
        ProviderWire.OPENAI,
        "https://api.groq.com/openai/v1",
        "llama-3.3-70b-versatile",
        null,
        null
    );

    private GroqPreset() {
    }
}
