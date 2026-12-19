package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class MoonshotPresets {
    public static final ProviderPreset GLOBAL = new ProviderPreset(
        "moonshotai",
        "Moonshot",
        ProviderWire.OPENAI,
        "https://api.moonshot.ai/v1",
        "kimi-k3",
        null,
        null
    );

    public static final ProviderPreset CN = new ProviderPreset(
        "moonshotai-cn",
        "Moonshot CN",
        ProviderWire.OPENAI,
        "https://api.moonshot.cn/v1",
        "kimi-k3",
        null,
        null
    );

    private MoonshotPresets() {
    }
}
