// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// The engine driver.
//
// Owns the active backends and pumps them: poll each backend for a finished
// page, hand it to the voice outlet. Backends never speak and never decide
// ordering among channels; they only produce PageModels. That separation is
// what lets a second channel (codepoint / texture / memory / screen) be added
// later without touching the speaker.

#pragma once

namespace SpeechEngine {

// Starts the engine if PSPOCRFEED is set. Safe to call repeatedly; the first
// call wins. Called from the platform init and from the probe enable path.
void EnsureFeedEngine();

// Stops the driver and every backend. Mainly for shutdown and for the
// diagnostic restart path.
void StopEngine();

}  // namespace SpeechEngine
