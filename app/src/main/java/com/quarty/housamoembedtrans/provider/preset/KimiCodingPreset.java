package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class KimiCodingPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "kimi-coding",
        "Kimi Coding",
        ProviderWire.OPENAI,
        "https://api.kimi.com/coding/v1",
        "k3",
        null,
        null
    );

    private KimiCodingPreset() {
    }
}
