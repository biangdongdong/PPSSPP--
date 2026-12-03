#pragma once

#include <cstddef>
#include <cstdint>

// Shared text judging rules (v8 criteria), used by every text channel:
// memory scanning (TextProbe), IO sniffing, draw/texture channels.
// Keeping one implementation avoids "each channel invents its own threshold".
namespace TextJudge {

inline bool IsCJK(uint16_t c) { return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF); }
inline bool IsKana(uint16_t c) { return c >= 0x3040 && c <= 0x30FF; }
inline bool IsPlain(uint16_t c) {
	return (c >= 0x20 && c <= 0x7E) || c == '\t' || c == '\r' || c == '\n' || c == 0x3000;
}
inline bool IsStrongPunct(uint16_t c) {
	return c == 0xFF0C || c == 0x3002 || c == 0xFF01 || c == 0xFF1F || c == 0x3001 ||
		c == 0x2026 || c == 0x2014 || c == 0x201C || c == 0x201D || c == 0x300C || c == 0x300D;
}

// Is this hanzi inside the "frequently used" block (GB2312 level-1 / Big5 common)?
// The Windows build converts through the real code pages. Other platforms fall
// back to a coarse range check, which is weaker; keep that in mind for mobile.
bool IsCommonHan(uint16_t c);

// v8 gate: usable prose only. Returns false for junk, menu fragments, binary noise.
bool ScoreUtf16(const uint16_t *s, size_t n, int &cjk, int &plain);

// Convenience: does this UTF-16 buffer contain at least one passing run?
bool HasProse(const uint16_t *s, size_t n);

}  // namespace TextJudge
