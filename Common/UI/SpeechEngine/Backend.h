// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// The text-acquisition backend interface. One implementation per machine or
// per channel.
//
// A backend answers exactly three questions and must not do anything else:
//   probe()    - can this channel read this game at all, and what is the proof
//   readPage() - what is on screen right now (or nothing - never invent text)
//   health()   - is the channel still working, and if not, why
//
// Backends do NOT speak, do NOT log pages, do NOT decide arbitration. That
// belongs to VoiceOut and the driver, so a new backend cannot introduce new
// behaviour by accident.

#pragma once

#include <stdint.h>
#include <string>

#include "Common/UI/SpeechEngine/PageModel.h"

namespace SpeechEngine {

struct ProbeResult {
	bool hit = false;
	float score = 0.0f;       // 0..1 confidence that this channel works here
	std::string evidence;     // human readable proof: hit count, sample text, sizes
	uint64_t atMs = 0;        // monotonic time of the probe
};

struct Health {
	bool ok = true;
	// Why the channel degraded, e.g. "texture address changed", "window cropped",
	// "feed file gone". Empty when ok.
	std::string degradedReason;
};

class Backend {
public:
	virtual ~Backend() {}

	// Short stable id used in logs and PageSource::name: "feed", "codepoint",
	// "tex", "mem", "ocr".
	virtual const char *Name() const = 0;

	// Must return within budgetMs. A probe that hangs is worse than a miss.
	virtual ProbeResult Probe(int budgetMs) = 0;

	// Returns true and fills out when there is a page. False means "nothing new"
	// and out is untouched. Implementations must be non-blocking: the driver
	// polls on its own schedule, and blocking here stalls every other channel.
	virtual bool ReadPage(PageModel *out) = 0;

	virtual Health CheckHealth() = 0;

	// Ask the backend to stop doing work. Must be safe to call twice and from
	// another thread.
	virtual void Stop() {}
};

}  // namespace SpeechEngine
