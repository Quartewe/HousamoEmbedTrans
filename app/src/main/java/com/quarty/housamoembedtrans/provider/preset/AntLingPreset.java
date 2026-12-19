package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class AntLingPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "ant-ling",
        "Ant Ling",
        ProviderWire.OPENAI,
        "https://api.ant-ling.com/v1",
        "ling-1",
        null,
        null
    );

    private AntLingPreset() {
    }
}
