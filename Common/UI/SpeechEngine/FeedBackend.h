// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// First backend: the external reader's feed file.
//
// The reader appends one UTF-8 line per new dialog line to
// <PSPOCRDIR>\ocr_feed.txt. A leading '@' means the page replaced the previous
// one. This backend is a pure transport: it turns one feed line into a
// one-block, one-line PageModel and queues it. Byte-for-byte identical text to
// the pre-engine code path, which is the Step 1 acceptance rule.

#pragma once

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "Common/UI/SpeechEngine/Backend.h"

namespace SpeechEngine {

class FeedBackend final : public Backend {
public:
	FeedBackend() {}
	~FeedBackend() override;

	// Spawns the polling thread. Safe to call twice.
	bool Start();

	const char *Name() const override { return "feed"; }

	ProbeResult Probe(int budgetMs) override;
	bool ReadPage(PageModel *out) override;
	Health CheckHealth() override;
	void Stop() override;

	std::string FeedPath() const;

private:
	void Run();

	std::thread thread_;
	std::atomic<bool> started_{false};
	std::atomic<bool> stop_{false};

	std::mutex queueLock_;
	std::deque<PageModel> queue_;

	std::atomic<uint64_t> pageId_{0};
	std::atomic<int> seenPages_{0};
	std::atomic<uint64_t> lastPageMs_{0};

	// Plain bool guarded by queueLock_ so two threads can read it cheaply.
	std::atomic<bool> fileMissing_{false};
};

}  // namespace SpeechEngine
