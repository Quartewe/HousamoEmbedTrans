#pragma once

namespace het::story_layout {
// Called on the Unity thread after Utage has assigned the full dialogue text.
void OnTextChanged(void* messageWindow);
void EndSession();
}
