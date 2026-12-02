#pragma once

#include <cstdint>

// Installs LAH's same-book expansion at AdvChapterData.AddScenario.
bool InstallLahPageRecHook(std::uintptr_t address);
