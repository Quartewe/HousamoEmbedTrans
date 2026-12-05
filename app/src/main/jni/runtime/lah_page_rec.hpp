#pragma once

#include <string>

namespace het::runtime { class HookBatch; }

// Installs LAH's same-book expansion at AdvChapterData.AddScenario.
bool InstallLahPageRecHook(het::runtime::HookBatch& batch, std::string& error);
