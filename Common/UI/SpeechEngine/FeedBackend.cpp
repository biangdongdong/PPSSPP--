// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/FeedBackend.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"

#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Common/Log.h"

#include <chrono>
#include <cstdio>
#include <vector>

namespace SpeechEngine {

namespace {

u64 NowMs() {
	using namespace std::chrono;
	static const auto t0 = steady_clock::now();
	return (u64)duration_cast<milliseconds>(steady_clock::now() - t0).count();
}

// Appends one diagnostic line next to the speech log. Never fails loudly.
void AppendDiag(const std::string &text) {
	FILE *f = File::OpenCFile(Path(DataPath("ocr_speech.log")), "a");
	if (f) {
		fprintf(f, "%s\n", text.c_str());
		fclose(f);
	}
}

}  // namespace

FeedBackend::~FeedBackend() {
	Stop();
}

std::string FeedBackend::FeedPath() const {
	return DataPath("ocr_feed.txt");
}

bool FeedBackend::Start() {
	if (started_.exchange(true))
		return true;
	// One-shot diagnostic so a silent reader can be told apart from a mistyped
	// path. Same text as before the engine existed.
	AppendDiag(std::string("[feed] thread started, feed=") + FeedPath());
	thread_ = std::thread(&FeedBackend::Run, this);
	return true;
}

void FeedBackend::Stop() {
	stop_ = true;
	if (thread_.joinable())
		thread_.join();
}

void FeedBackend::Run() {
	size_t offset = 0;
	std::string pending;
	int miss = 0;

	while (!stop_) {
		FILE *f = File::OpenCFile(Path(FeedPath()), "rb");
		if (!f && ++miss == 1) {
			AppendDiag(std::string("[feed] cannot open ") + FeedPath());
		}
		if (f) {
			miss = 0;
			fileMissing_ = false;
			fseek(f, 0, SEEK_END);
			long len = ftell(f);
			// The external reader truncates the feed file when it restarts. If we
			// kept a larger offset, we would sit forever waiting for the file to
			// grow past it and never read anything (the reader looks dead).
			if (len < (long)offset)
				offset = 0;
			if (len > (long)offset) {
				fseek(f, (long)offset, SEEK_SET);
				std::vector<char> buf((size_t)(len - offset) + 1, 0);
				size_t got = fread(buf.data(), 1, (size_t)(len - offset), f);
				offset += got;
				pending.append(buf.data(), got);
			}
			fclose(f);

			// Drain complete lines only. A half line stays in pending.
			size_t nl;
			while ((nl = pending.find('\n')) != std::string::npos) {
				std::string line = pending.substr(0, nl);
				pending.erase(0, nl + 1);
				while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
					line.pop_back();
				while (!line.empty() && line.front() == ' ')
					line.erase(line.begin());

				// A leading '@' means "this page replaced the previous one": cut off
				// whatever is still speaking instead of queueing behind it.
				bool interrupt = false;
				if (!line.empty() && line.front() == '@') {
					line.erase(line.begin());
					interrupt = true;
				}
				while (!line.empty() && line.front() == ' ')
					line.erase(line.begin());

				if (line.empty())
					continue;

				PageModel page;
				page.page_id = pageId_++;
				page.interrupt = interrupt;
				page.settledMs = NowMs();

				PageLine pl;
				pl.text = line;
				pl.order = 0;
				page.lines.push_back(pl);

				PageBlock blk;
				blk.type = BlockType::DIALOG;
				blk.lineIndex.push_back(0);
				page.blocks.push_back(blk);

				PageSource src;
				src.name = "feed";
				src.score = 1.0f;
				page.sources.push_back(src);

				page.FinalizeHash();
				lastPageMs_ = page.settledMs;
				seenPages_++;

				{
					std::lock_guard<std::mutex> lock(queueLock_);
					queue_.push_back(page);
				}

				// Diagnostics mirror: the same line the old code wrote right after
				// speaking, so existing session logs stay comparable.
				AppendDiag(line);
			}
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
	}
}

ProbeResult FeedBackend::Probe(int budgetMs) {
	ProbeResult r;
	r.atMs = NowMs();
	int seen = seenPages_;
	if (seen > 0) {
		r.hit = true;
		r.score = 1.0f;
		r.evidence = "feed pages=" + std::to_string(seen);
	} else {
		r.hit = false;
		r.score = 0.0f;
		r.evidence = std::string("no feed page yet, file=") + FeedPath();
	}
	return r;
}

bool FeedBackend::ReadPage(PageModel *out) {
	std::lock_guard<std::mutex> lock(queueLock_);
	if (queue_.empty())
		return false;
	*out = queue_.front();
	queue_.pop_front();
	return true;
}

Health FeedBackend::CheckHealth() {
	Health h;
	if (fileMissing_) {
		h.ok = false;
		h.degradedReason = std::string("feed file missing: ") + FeedPath();
	}
	return h;
}

}  // namespace SpeechEngine
