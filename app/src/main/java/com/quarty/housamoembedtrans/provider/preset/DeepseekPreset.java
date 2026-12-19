package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class DeepseekPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "deepseek",
        "DeepSeek",
        ProviderWire.OPENAI,
        "https://api.deepseek.com",
        "deepseek-v4-pro",
        null,
        null
    );

    private DeepseekPreset() {
    }
}
