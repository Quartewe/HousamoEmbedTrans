package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class BasetenPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "baseten",
        "Baseten",
        ProviderWire.OPENAI,
        "https://inference.baseten.co/v1",
        "openai/gpt-oss-120b",
        null,
        null
    );

    private BasetenPreset() {
    }
}
