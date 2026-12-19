package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class XiaomiPresets {
    public static final ProviderPreset API = new ProviderPreset(
        "xiaomi",
        "Xiaomi",
        ProviderWire.OPENAI,
        "https://api.xiaomimimo.com/v1",
        "mimo-v2.6-flash",
        null,
        null
    );

    public static final ProviderPreset AMS = new ProviderPreset(
        "xiaomi-token-plan-ams",
        "Xiaomi Token Plan AMS",
        ProviderWire.OPENAI,
        "https://token-plan-ams.xiaomimimo.com/v1",
        "mimo-v2.6-flash",
        null,
        null
    );

    public static final ProviderPreset CN = new ProviderPreset(
        "xiaomi-token-plan-cn",
        "Xiaomi Token Plan CN",
        ProviderWire.OPENAI,
        "https://token-plan-cn.xiaomimimo.com/v1",
        "mimo-v2.6-flash",
        null,
        null
    );

    public static final ProviderPreset SGP = new ProviderPreset(
        "xiaomi-token-plan-sgp",
        "Xiaomi Token Plan SGP",
        ProviderWire.OPENAI,
        "https://token-plan-sgp.xiaomimimo.com/v1",
        "mimo-v2.6-flash",
        null,
        null
    );

    private XiaomiPresets() {
    }
}
