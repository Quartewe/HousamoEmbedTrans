package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class ZaiPresets {
    public static final ProviderPreset GLOBAL = new ProviderPreset(
        "zai",
        "Z.AI",
        ProviderWire.OPENAI,
        "https://api.z.ai/api/coding/paas/v4",
        "glm-5.2",
        null,
        null
    );

    public static final ProviderPreset CN = new ProviderPreset(
        "zai-coding-cn",
        "Z.AI Coding CN",
        ProviderWire.OPENAI,
        "https://open.bigmodel.cn/api/coding/paas/v4",
        "glm-5.2",
        null,
        null
    );

    private ZaiPresets() {
    }
}
