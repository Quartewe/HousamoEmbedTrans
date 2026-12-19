package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class HuggingfacePreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "huggingface",
        "Hugging Face",
        ProviderWire.OPENAI,
        "https://router.huggingface.co/v1",
        "meta-llama/Llama-3.3-70B-Instruct",
        null,
        null
    );

    private HuggingfacePreset() {
    }
}
