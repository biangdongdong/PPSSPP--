// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// The single data contract of the reading engine.
//
// Every backend (codepoint stream, texture tiles, guest memory, screen OCR)
// produces a PageModel and nothing else. Every consumer (voice out, regression
// mirror, log writer) reads a PageModel and nothing else. If a backend has
// something the contract cannot carry, the contract is wrong - do not smuggle
// it through a side channel.

#pragma once

#include <stdint.h>
#include <string>
#include <vector>

namespace SpeechEngine {

// Stable 64-bit FNV-1a over the UTF-8 bytes. Used for page_hash and line_hash.
// Deliberately not std::hash, which is not stable across runtimes.
uint64_t StableHash(const std::string &utf8);

// What kind of thing a block is. The voice layer treats ui/system differently
// from dialog: only dialog is read out in full by default.
enum class BlockType {
	DIALOG = 0,   // story text, the main thing
	CHOICE = 1,   // selectable options
	PROMPT = 2,   // question / tutorial that must be answered
	SYSTEM = 3,   // save ok, load failed, memory card notices
	UI = 4,       // menu labels, status bar - low priority, may be skipped
	UNKNOWN = 5,
};

const char *BlockTypeName(BlockType type);

// A rectangle in screen pixels, page-local. Zero means "not known", which is
// legal: a codepoint backend has no geometry and must not invent one.
struct BBox {
	int x = 0;
	int y = 0;
	int w = 0;
	int h = 0;
	bool valid() const { return w > 0 && h > 0; }
};

// One rendered line of text.
struct PageLine {
	std::string text;      // UTF-8
	BBox box;
	int ink_h = 0;         // measured glyph height, 0 = unknown
	int order = 0;         // reading order inside the page, ascending
	float confidence = 1.0f;
	uint64_t hash = 0;     // StableHash(text), filled by the backend
};

// One semantic block: a dialog window, an option list, a status bar, ...
struct PageBlock {
	BlockType type = BlockType::UNKNOWN;
	BBox box;
	std::vector<int> lineIndex;  // indices into PageModel::lines
};

// Which option is highlighted, when the page is a choice.
// Exactly one candidate is allowed. Two candidates means "not sure" and the
// voice layer must say so instead of guessing.
struct PageCursor {
	bool present = false;
	int blockIndex = -1;  // index into blocks, -1 = unknown
	int itemIndex = -1;   // 0-based item inside that block
	int itemCount = 0;
	bool ambiguous = false;
};

// Which backend contributed, and how strongly. Kept for arbitration and for
// regression statistics: "this page was read by memory+ocr, agreed 0.93".
struct PageSource {
	std::string name;      // "feed", "codepoint", "tex", "mem", "ocr"
	float score = 1.0f;
};

struct PageModel {
	// Identity. page_id is a monotonic counter from the producing backend;
	// page_hash covers the WHOLE page so an unchanged screen never re-speaks.
	uint64_t page_id = 0;
	uint64_t page_hash = 0;

	std::vector<PageBlock> blocks;
	std::vector<PageLine> lines;

	PageCursor cursor;

	std::vector<PageSource> sources;

	// Text that is visibly there but could not be recognized. A count of
	// characters, not a guess at content. Must be surfaced to the user - never
	// silently dropped, or the reader will believe a half sentence is the whole
	// sentence.
	int unreadableLen = 0;

	// Set when this page must cut off whatever is still being spoken (a new
	// page replaced the old one). Equivalent to the old '@' marker in the feed.
	bool interrupt = false;

	// Monotonic time the page became final, in milliseconds.
	uint64_t settledMs = 0;

	bool empty() const { return lines.empty(); }

	// Recomputes page_hash from line texts in reading order. Call after filling
	// lines so every backend hashes pages the same way.
	void FinalizeHash();

	// Concatenates dialog lines in reading order. Used by the regression mirror
	// and by the fallback speaker.
	std::string DialogText() const;
};

}  // namespace SpeechEngine
