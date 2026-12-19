package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class AzurePreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "azure",
        "Azure OpenAI",
        ProviderWire.OPENAI_RESPONSES,
        "https://{resource}.openai.azure.com/openai/v1",
        "gpt-6-luna",
        ProviderWire.AUTH_API_KEY,
        null,
        "resource"
    );

    private AzurePreset() {
    }
}
