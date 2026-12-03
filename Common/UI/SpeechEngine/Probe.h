// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// Step 2 probe: one shot per game start, decide which text channel can be
// trusted here and which one can act as the second opinion.
//
// The probe never speaks and never changes what is read on screen. It only
// writes down evidence: how many pages each backend delivered, how many
// plain-text lines the memory scan found, whether the codepoint hook or the
// texture dump ever fired. Wrong selections have to be explainable from that
// file alone, otherwise the probe is just another guess.

#pragma once

#include <functional>
#include <string>
#include <vector>

namespace SpeechEngine {

class Backend;

struct ProbeChannelResult {
	std::string id;        // "feed", "codepoint", "mem", "tex", "ocr"
	bool hit = false;
	float score = 0.0f;    // 0..1
	std::string evidence;  // printable proof, ASCII plus UTF-8 paths
};

// Platform code registers the evidence sources it can reach (memory scan,
// sceFont hook, texture dump) so this file stays platform neutral.
using ProbeChannelFn = std::function<ProbeChannelResult()>;
void RegisterProbeChannel(const std::string &id, ProbeChannelFn fn);

// Called by the engine once the driver exists. Re-arms for every new session.
void StartSession(const std::vector<Backend *> &backends);

// Called from the driver loop; evaluates once after the probe window.
void Tick();

// Called on engine stop: backend pointers must not outlive the backends.
void ForgetSession();

}  // namespace SpeechEngine