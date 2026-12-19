package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class QwenTokenPlanPresets {
    public static final ProviderPreset GLOBAL = new ProviderPreset(
        "qwen-token-plan",
        "Qwen Token Plan",
        ProviderWire.OPENAI,
        "https://token-plan.maas.qwencloudapi.com/compatible-mode/v1",
        "qwen4-max",
        null,
        null
    );

    public static final ProviderPreset CN = new ProviderPreset(
        "qwen-token-plan-cn",
        "Qwen Token Plan CN",
        ProviderWire.OPENAI,
        "https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1",
        "qwen4-max",
        null,
        null
    );

    public static final ProviderPreset INDIVIDUAL = new ProviderPreset(
        "qwen-token-plan-individual",
        "Qwen Token Plan Individual",
        ProviderWire.OPENAI,
        "https://token-plan.maas.qwencloudapi.com/compatible-mode/v1",
        "qwen4-max",
        null,
        null
    );

    public static final ProviderPreset INDIVIDUAL_CN = new ProviderPreset(
        "qwen-token-plan-individual-cn",
        "Qwen Token Plan Individual CN",
        ProviderWire.OPENAI,
        "https://token-plan.maas.qianwenaiapi.com/compatible-mode/v1",
        "qwen4-max",
        null,
        null
    );

    private QwenTokenPlanPresets() {
    }
}
