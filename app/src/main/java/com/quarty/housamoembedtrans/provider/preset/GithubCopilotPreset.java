package com.quarty.housamoembedtrans.provider.preset;

import com.quarty.housamoembedtrans.provider.ProviderPreset;
import com.quarty.housamoembedtrans.provider.ProviderWire;

public final class GithubCopilotPreset {
    public static final ProviderPreset PRESET = new ProviderPreset(
        "github-copilot",
        "GitHub Copilot",
        ProviderWire.OPENAI_RESPONSES,
        "https://api.individual.githubcopilot.com",
        "gpt-6-luna",
        null,
        ProviderPreset.headers("User-Agent", "GitHubCopilotChat/0.35.0", "Editor-Version", "vscode/1.107.0", "Editor-Plugin-Version", "copilot-chat/0.35.0", "Copilot-Integration-Id", "vscode-chat")
    );

    private GithubCopilotPreset() {
    }
}
