package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class OpencodePresets {
    public static final ProviderPreset ZEN = new ProviderPreset(
        "opencode",
        "OpenCode Zen",
        ProviderWire.OPENAI,
        "https://opencode.ai/inference/openai/v1",
        "kimi-k3",
        null,
        null
    );

    public static final ProviderPreset GO = new ProviderPreset(
        "opencode-go",
        "OpenCode Go",
        ProviderWire.OPENAI,
        "https://opencode.ai/inference/go/v1",
        "kimi-k3",
        null,
        null
    );

    private OpencodePresets() {
    }
}
