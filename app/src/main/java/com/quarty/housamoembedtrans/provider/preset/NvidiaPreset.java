package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class NvidiaPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "nvidia",
        "NVIDIA",
        ProviderWire.OPENAI,
        "https://integrate.api.nvidia.com/v1",
        "nvidia/llama-3.3-nemotron-super-49b-v1",
        null,
        ProviderPreset.headers("NVCF-POLL-SECONDS", "3600")
    );

    private NvidiaPreset() {
    }
}
