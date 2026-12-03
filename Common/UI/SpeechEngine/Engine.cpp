// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/Engine.h"
#include "Common/UI/SpeechEngine/FeedBackend.h"
#include "Common/UI/SpeechEngine/Probe.h"
#include "Common/UI/SpeechEngine/VoiceOut.h"

#include "Common/Log.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdlib.h>
#include <thread>
#include <vector>

namespace SpeechEngine {

namespace {

std::mutex g_lock;
bool g_started = false;
std::atomic<bool> g_stop{false};
std::thread g_driver;

// Guard: StopEngine before g_driver is destroyed, otherwise a joinable thread
// at static-destruction time aborts the process on exit.
struct EngineThreadGuard {
	~EngineThreadGuard() { StopEngine(); }
};
EngineThreadGuard g_engineThreadGuard;
std::vector<std::unique_ptr<Backend>> g_backends;

// Driver tick. Short enough that a queued page is spoken within a frame or two
// of the backend handing it over; long enough to cost nothing.
const int kDriverTickMs = 20;

void DriverLoop() {
	while (!g_stop) {
		PageModel page;
		// Drain every backend fully, in registration order, so a burst of pages
		// keeps the order the backends produced them in.
		for (size_t i = 0; i < g_backends.size(); i++) {
			while (g_backends[i]->ReadPage(&page)) {
				SpeakPage(page);
			}
		}
		SpeechEngine::Tick();
		std::this_thread::sleep_for(std::chrono::milliseconds(kDriverTickMs));
	}
}

}  // namespace

void EnsureFeedEngine() {
	std::lock_guard<std::mutex> lock(g_lock);
	if (g_started)
		return;
	g_started = true;

	if (!getenv("PSPOCRFEED")) {
		INFO_LOG(Log::Common, "Reading engine not started (PSPOCRFEED unset)");
		return;
	}

	std::unique_ptr<FeedBackend> feed(new FeedBackend());
	if (!feed->Start()) {
		WARN_LOG(Log::Common, "Feed backend failed to start");
		return;
	}
	g_backends.push_back(std::unique_ptr<Backend>(feed.release()));
	{
		// The probe keeps raw pointers, so hand it a copy and clear it on stop.
		std::vector<Backend *> raw;
		for (size_t i = 0; i < g_backends.size(); i++)
			raw.push_back(g_backends[i].get());
		SpeechEngine::StartSession(raw);
	}

	g_stop = false;
	g_driver = std::thread(DriverLoop);
	INFO_LOG(Log::Common, "Reading engine started, backends=%d", (int)g_backends.size());
}

void StopEngine() {
	std::lock_guard<std::mutex> lock(g_lock);
	if (!g_started)
		return;
	g_stop = true;
	if (g_driver.joinable())
		g_driver.join();
	SpeechEngine::ForgetSession();
	for (size_t i = 0; i < g_backends.size(); i++)
		g_backends[i]->Stop();
	g_backends.clear();
	g_started = false;
}

}  // namespace SpeechEngine
