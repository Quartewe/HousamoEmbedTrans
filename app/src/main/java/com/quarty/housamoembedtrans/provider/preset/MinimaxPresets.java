package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class MinimaxPresets {
    public static final ProviderPreset GLOBAL = new ProviderPreset(
        "minimax",
        "MiniMax",
        ProviderWire.ANTHROPIC,
        "https://api.minimax.io/anthropic",
        "MiniMax-M3",
        null,
        null
    );

    public static final ProviderPreset CN = new ProviderPreset(
        "minimax-cn",
        "MiniMax CN",
        ProviderWire.ANTHROPIC,
        "https://api.minimaxi.com/anthropic",
        "MiniMax-M3",
        null,
        null
    );

    private MinimaxPresets() {
    }
}
