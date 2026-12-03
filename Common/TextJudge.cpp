#include "Common/TextJudge.h"

#if defined(_WIN32)
#include <windows.h>
#endif

namespace TextJudge {

bool IsCommonHan(uint16_t c) {
	static signed char cache[65536];
	if (c < 0x3000) return false;
	if (cache[c]) return cache[c] > 0;
	bool common = false;
	if (IsCJK(c)) {
#if defined(_WIN32)
		char mb[4] = { 0 };
		int n = WideCharToMultiByte(936, 0, (LPCWSTR)&c, 1, mb, 4, nullptr, nullptr);
		if (n == 2 && (unsigned char)mb[0] >= 0xB0 && (unsigned char)mb[0] <= 0xD7 &&
			(unsigned char)mb[1] >= 0xA1 && (unsigned char)mb[1] <= 0xFE)
			common = true;
		if (!common) {
			int m = WideCharToMultiByte(950, 0, (LPCWSTR)&c, 1, mb, 4, nullptr, nullptr);
			if (m == 2 && (unsigned char)mb[0] >= 0xA4 && (unsigned char)mb[0] <= 0xC6)
				common = true;
		}
#else
		// Coarse cross-platform approximation: most frequent characters live
		// in the low half of the CJK block. Weak but cheap; refine later with
		// an embedded 3755-char table generated from GB2312 level-1.
		common = (c >= 0x4E00 && c <= 0x9FA5);
#endif
	}
	cache[c] = common ? 1 : -1;
	return common;
}

bool ScoreUtf16(const uint16_t *s, size_t n, int &cjkOut, int &plainOut) {
	cjkOut = 0;
	plainOut = 0;
	if (!s || n < 6 || n > 4000) return false;
	int strong = 0, kana = 0, common = 0, rare = 0;
	for (size_t i = 0; i < n; ++i) {
		uint16_t c = s[i];
		if (IsStrongPunct(c)) strong++;
		if (IsCJK(c)) {
			cjkOut++;
			if (IsCommonHan(c)) ++common; else ++rare;
		} else if (IsKana(c)) {
			cjkOut++;
			++kana;
			++common;
		} else if (IsPlain(c)) {
			plainOut++;
		} else {
			return false;
		}
	}
	if (cjkOut < 6 || plainOut < 1 || strong < 1) return false;
	if (common < 4) return false;
	if (common * 8 < cjkOut * 7) return false;
	if (rare * 3 > cjkOut) return false;
	if (kana * 8 > cjkOut) return false;

	int run = 1, maxRun = 1;
	for (size_t i = 1; i < n; ++i) {
		if (s[i] == s[i - 1]) { if (++run > maxRun) maxRun = run; } else run = 1;
	}
	if (maxRun >= 3) return false;

	uint16_t last = 0;
	for (size_t i = n; i > 0; --i) {
		uint16_t c = s[i - 1];
		if (c == ' ' || c == '\t' || c == 0x3000) continue;
		last = c;
		break;
	}
	switch (last) {
	case 0x3002: case 0xFF01: case 0xFF1F: case 0xFF0E: case 0x2026: case 0x2014:
	case 0x300D: case 0x300F: case 0xFF09: case 0x3011: case 0x0021: case 0x003F:
	case 0x002E: case 0xFF1A: case 0x003A:
		break;
	default:
		return false;
	}
	return true;
}

bool HasProse(const uint16_t *s, size_t n) {
	if (!s || n < 6) return false;
	size_t start = 0;
	for (size_t i = 0; i <= n; ++i) {
		bool boundary = (i == n) || !IsPlain(s[i]) && !IsCJK(s[i]) && !IsKana(s[i]) && !IsStrongPunct(s[i]);
		if (boundary) {
			int cjk = 0, p = 0;
			if (i - start >= 6 && ScoreUtf16(s + start, i - start, cjk, p))
				return true;
			start = i + 1;
		}
	}
	return false;
}

}  // namespace TextJudge
