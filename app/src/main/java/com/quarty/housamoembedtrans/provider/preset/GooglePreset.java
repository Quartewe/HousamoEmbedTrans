package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class GooglePreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "google",
        "Google",
        ProviderWire.GOOGLE,
        "https://generativelanguage.googleapis.com/v1beta",
        "gemini-flash-latest",
        null,
        null
    );

    private GooglePreset() {
    }
}
