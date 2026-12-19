package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class XaiPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "xai",
        "xAI",
        ProviderWire.OPENAI_RESPONSES,
        "https://api.x.ai/v1",
        "grok-4",
        null,
        null
    );

    private XaiPreset() {
    }
}
