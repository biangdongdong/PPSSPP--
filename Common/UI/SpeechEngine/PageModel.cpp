// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/PageModel.h"

#include <algorithm>

namespace SpeechEngine {

uint64_t StableHash(const std::string &utf8) {
	uint64_t h = 1469598103934665603ULL;
	for (size_t i = 0; i < utf8.size(); i++) {
		h ^= (uint64_t)(unsigned char)utf8[i];
		h *= 1099511628211ULL;
	}
	return h;
}

const char *BlockTypeName(BlockType type) {
	switch (type) {
	case BlockType::DIALOG: return "dialog";
	case BlockType::CHOICE: return "choice";
	case BlockType::PROMPT: return "prompt";
	case BlockType::SYSTEM: return "system";
	case BlockType::UI: return "ui";
	default: return "unknown";
	}
}

void PageModel::FinalizeHash() {
	uint64_t h = 1469598103934665603ULL;
	// Sort defensively by reading order so a backend that fills lines out of
	// order still hashes the same page the same way.
	std::vector<const PageLine *> ordered;
	ordered.reserve(lines.size());
	for (size_t i = 0; i < lines.size(); i++)
		ordered.push_back(&lines[i]);
	std::sort(ordered.begin(), ordered.end(), [](const PageLine *a, const PageLine *b) {
		return a->order < b->order;
	});
	for (size_t i = 0; i < ordered.size(); i++) {
		const std::string &t = ordered[i]->text;
		for (size_t k = 0; k < t.size(); k++) {
			h ^= (uint64_t)(unsigned char)t[k];
			h *= 1099511628211ULL;
		}
		h ^= 0x0A;  // line separator, so "ab"+"c" != "a"+"bc"
		h *= 1099511628211ULL;
	}
	page_hash = h;
	for (size_t i = 0; i < lines.size(); i++)
		lines[i].hash = StableHash(lines[i].text);
}

std::string PageModel::DialogText() const {
	std::vector<const PageLine *> ordered;
	ordered.reserve(lines.size());
	for (size_t i = 0; i < lines.size(); i++)
		ordered.push_back(&lines[i]);
	std::sort(ordered.begin(), ordered.end(), [](const PageLine *a, const PageLine *b) {
		return a->order < b->order;
	});
	std::string out;
	for (size_t i = 0; i < ordered.size(); i++) {
		if (ordered[i]->text.empty())
			continue;
		out += ordered[i]->text;
	}
	return out;
}

}  // namespace SpeechEngine
