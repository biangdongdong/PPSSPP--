// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// The voice outlet. It eats a PageModel and nothing else: it does not know
// whether the text came from a codepoint stream, a texture, memory or the
// screen. That is the whole point - the speaker must be swappable without
// touching any backend.
//
// Step 1 note: the outlet currently speaks one utterance per page, which for
// the line-at-a-time feed backend reproduces the old behaviour exactly.

#pragma once

#include "Common/UI/SpeechEngine/PageModel.h"

namespace SpeechEngine {

// Speaks the page if it has anything to say. Silent on an empty page.
// Returns true when something was handed to the speech queue.
bool SpeakPage(const PageModel &page);

}  // namespace SpeechEngine
