#pragma once

namespace UI {

// Pushes the accessibility settings in g_Config into the speech backend, and
// keeps the game-audio ducking in sync with them. Safe to call at any time.
void ApplySpeechSettings();

// Wires the ducking callback once at startup. Called from ApplySpeechSettings
// too, so a single call is enough in most cases.
void InitSpeechDucking();

}  // namespace UI
