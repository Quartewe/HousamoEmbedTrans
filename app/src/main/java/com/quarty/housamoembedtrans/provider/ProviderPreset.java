package com.quarty.housamoembedtrans.provider;

import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Map;

/** One Pi built-in provider, reduced to the fields this app can pre-fill. */
public final class ProviderPreset {
    public final String id;
    public final String name;
    public final String protocol;
    public final String baseUrl;
    public final String defaultModel;
    /** Null uses the protocol default. */
    public final String authStyle;
    public final Map<String, String> headers;
    /** Extra settings keys substituted into {@code {resource}}, {@code {account}} or {@code {gateway}}. */
    public final String[] fields;

    public ProviderPreset(
        String id,
        String name,
        String protocol,
        String baseUrl,
        String defaultModel,
        String authStyle,
        Map<String, String> headers,
        String... fields
    ) {
        this.id = id;
        this.name = name;
        this.protocol = protocol;
        this.baseUrl = baseUrl;
        this.defaultModel = defaultModel;
        this.authStyle = authStyle;
        this.headers = headers == null || headers.isEmpty()
            ? Collections.<String, String>emptyMap()
            : Collections.unmodifiableMap(new LinkedHashMap<String, String>(headers));
        this.fields = fields == null ? new String[0] : fields.clone();
    }

    public boolean needsField(String field) {
        for (String candidate : fields) {
            if (candidate.equals(field)) {
                return true;
            }
        }
        return false;
    }

    public static Map<String, String> headers(String... pairs) {
        if (pairs.length % 2 != 0) {
            throw new IllegalArgumentException("header pairs must be even");
        }
        LinkedHashMap<String, String> headers = new LinkedHashMap<>();
        for (int index = 0; index < pairs.length; index += 2) {
            headers.put(pairs[index], pairs[index + 1]);
        }
        return headers;
    }
}
