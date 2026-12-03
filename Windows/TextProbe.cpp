#include "stdafx.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "Common/Log.h"
#include "Common/Data/Encoding/Utf8.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"
#include "Common/TextJudge.h"
#include "Common/UI/Speech.h"
#include "Core/MemMap.h"
#include "Core/Debugger/Breakpoints.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Windows/TextProbe.h"

extern u32 g_wlDumpPcLo;
extern u32 g_wlDumpPcHi;
extern int g_wlDumpReg;
extern int g_wlDumpLen;

namespace TextProbe {
namespace {

const uint32_t kRamBase = 0x08000000;   // PSP RAM base, covers 0x08000000..0x0A000000
const size_t kRamSize = 32u * 1024u * 1024u;
const size_t kPageSize = 4096;
const size_t kBlockSize = 8192;
const size_t kPad = 512;
const size_t kMaxChars = 600;
const size_t kPollMs = 300;
const DWORD kMapRefreshMs = 2000;

struct Region { const uint8_t *data; size_t size; uint32_t base; size_t absOff; };
struct TextRec { int enc; std::string text; uint32_t lastAddr; int polls; bool announced; };

std::mutex g_logMutex;
std::atomic<bool> g_running{false};
std::thread g_thread;

// Guard: join the sampler before the global thread object is destroyed.
// A joinable std::thread at static-destruction time calls std::terminate.
struct ProbeThreadGuard {
	~ProbeThreadGuard() { Stop(); }
};
ProbeThreadGuard g_probeThreadGuard;
std::vector<uint8_t> g_shadow;
std::vector<uint8_t> g_pageOk;
std::map<std::string, TextRec> g_texts;
std::set<std::string> g_dumped;
int g_rawCount = 0;
std::atomic<int> g_scanCount{0};

// A text that just reached "seen twice" inside one scan pass. Whether it is
// actually spoken depends on how many of them graduate in that same pass:
// a burst means the game loaded a whole script file, not that the screen
// swapped one dialogue line.
struct Pending { int enc; uint32_t addr; std::string text; };
std::vector<Pending> g_pending;
int g_shiftLogged = 0;
const size_t kBurstLimit = 3;

// Bounding box of every address a text was ever accepted at. Used to keep
// the cursor hunt pointed at the script data, not at code or heap.
uint32_t g_textLo = 0xFFFFFFFFu;
uint32_t g_textHi = 0;

// Bounding box of the addresses of lines that passed the full "clean sentence"
// gates (the ones actually spoken). Narrower than g_textLo/Hi, so a read-watch
// over it sees mostly dialogue, not the whole string table.
uint32_t g_cleanLo = 0xFFFFFFFFu;
uint32_t g_cleanHi = 0;

bool SafeRead(const void *p, void *dst, size_t n) {
	SIZE_T got = 0;
	return ReadProcessMemory(GetCurrentProcess(), p, dst, n, &got) != 0 && got >= n;
}

void Log(const std::string &s) {
	std::lock_guard<std::mutex> g(g_logMutex);
	std::ofstream f(ConvertUTF8ToWString(SpeechEngine::DebugPath("text_probe.log")).c_str(), std::ios::app);
	if (f) f << s << "\n";
}

void AppendRaw(const std::string &s) {
	std::lock_guard<std::mutex> g(g_logMutex);
	std::ofstream f(ConvertUTF8ToWString(SpeechEngine::DebugPath("probe_raw.log")).c_str(), std::ios::app);
	if (f) f << s;
}

std::string Hex32(uint32_t v) {
	char b[16];
	snprintf(b, sizeof(b), "%08X", v);
	return std::string(b);
}

std::string Stamp();

inline bool IsCJK(uint16_t c) { return (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0x3400 && c <= 0x4DBF); }
inline bool IsKana(uint16_t c) { return c >= 0x3040 && c <= 0x30FF; }
inline bool IsPlain(uint16_t c) {
	if (c >= 0x3000 && c <= 0x303F) return true;
	if (c >= 0xFF01 && c <= 0xFF5E) return true;
	if (c >= 0x2010 && c <= 0x2027) return true;
	if (c == 0x20 || c == 0x09) return true;
	return c >= 0x21 && c <= 0x7E;
}
inline bool PageOk(const Region &r, size_t off) {
	size_t i = (r.absOff + off) / kPageSize;
	return i < g_pageOk.size() && g_pageOk[i] != 0;
}

std::string ToUtf8(const std::wstring &ws) {
	if (ws.empty()) return std::string();
	int n = WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
	if (n <= 0) return std::string();
	std::string o((size_t)n, '\0');
	WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), o.data(), n, nullptr, nullptr);
	return o;
}

std::wstring DecodeMB(const uint8_t *p, size_t n, uint32_t cp) {
	if (!n) return std::wstring();
	int need = MultiByteToWideChar(cp, 0, (LPCCH)p, (int)n, nullptr, 0);
	if (need <= 0) return std::wstring();
	std::wstring o((size_t)need, L'\0');
	MultiByteToWideChar(cp, 0, (LPCCH)p, (int)n, o.data(), need);
	return o;
}

// Replace C-style format specs (%s, %d, %3u, %-5.2f ...) with a neutral word so
// the speech layer never reads "percent s". A lone '%' that is not part of a
// valid spec is kept as-is.
std::string FixPlaceholders(const std::string &in) {
	static const char *kConv = "sdifguxoceEXFGA";
	std::string out;
	out.reserve(in.size());
	size_t i = 0;
	while (i < in.size()) {
		if (in[i] != '%') { out.push_back(in[i]); ++i; continue; }
		size_t j = i + 1;
		while (j < in.size() && (in[j] == '-' || in[j] == '+' || in[j] == ' ' ||
			in[j] == '#' || in[j] == '0')) ++j;
		while (j < in.size() && in[j] >= '0' && in[j] <= '9') ++j;
		if (j < in.size() && in[j] == '.') { ++j; while (j < in.size() && in[j] >= '0' && in[j] <= '9') ++j; }
		while (j < in.size() && (in[j] == 'l' || in[j] == 'h' || in[j] == 'z' ||
			in[j] == 't' || in[j] == 'j')) ++j;
		if (j < in.size() && in[j] != '\0' && strchr(kConv, in[j]) != nullptr) {
			out += "\xE6\x9F\x90";  // U+67D0 "mou", i.e. "someone / certain"
			i = j + 1;
			continue;
		}
		out.push_back('%');
		++i;
	}
	return out;
}

// A decoded hanzi is "common" if it lives in the GB2312 level-1 block
// (0xB0A1-0xD7F9) or the Big5 frequently-used block (0xA440-0xC67E).
// Random bytes decoded as CJK land mostly outside those blocks, so this is a
// cheap and much stronger signal than plain code-range checks.
bool IsCommonHan(uint16_t c) {
	static signed char cache[65536];
	if (c < 0x3000) return false;
	if (cache[c]) return cache[c] > 0;
	bool common = false;
	if (c >= 0x4E00 && c <= 0x9FFF) {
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
	}
	cache[c] = common ? 1 : -1;
	return common;
}

bool Score(const std::wstring &ws, int &cjk, int &p) {
	return TextJudge::ScoreUtf16((const uint16_t *)ws.c_str(), ws.size(), cjk, p);
}

inline bool GbLead(uint8_t b) { return b >= 0x81 && b <= 0xFE; }
inline bool SjisLead(uint8_t b) { return (b >= 0x81 && b <= 0x9F) || (b >= 0xE0 && b <= 0xFC); }
inline bool Big5Lead(uint8_t b) { return b >= 0x81 && b <= 0xFE; }
// Big5 trail byte ranges: 0x40-0x7E and 0xA1-0xFE
inline bool Big5Trail(uint8_t b) { return (b >= 0x40 && b <= 0x7E) || (b >= 0xA1 && b <= 0xFE); }
// Double-byte lead byte for the given mode (0=gbk, 1=sjis, 2=big5)
inline bool MbLead(uint8_t b, int mode) {
	if (mode == 2) return Big5Lead(b);
	return mode == 1 ? SjisLead(b) : GbLead(b);
}
// Valid trail byte for the given mode
inline bool MbTrail(uint8_t b, int mode) {
	if (mode == 2) return Big5Trail(b);
	return b >= 0x40 && b <= 0xFC && b != 0x7F;
}

void ScanU16(const Region &r, std::vector<std::pair<uint32_t, std::string>> &out) {
	for (int parity = 0; parity < 2; ++parity) {
		size_t off = parity;
		while (off + 6 <= r.size) {
			if (!PageOk(r, off)) {
				size_t next = ((r.absOff + off) / kPageSize + 1) * kPageSize;
				off = next > r.absOff ? next - r.absOff + parity : r.size;
				continue;
			}
			uint16_t c = *(const uint16_t *)(r.data + off);
			if (!IsCJK(c) && !IsKana(c)) { off += 2; continue; }
			size_t st = off;
			while (off + 2 <= r.size && PageOk(r, off)) {
				uint16_t ch = *(const uint16_t *)(r.data + off);
				if (!IsCJK(ch) && !IsKana(ch) && !IsPlain(ch)) break;
				off += 2;
				if ((off - st) / 2 >= kMaxChars) break;
			}
			size_t n = (off - st) / 2;
			if (n >= 6) {
				std::wstring ws;
				for (size_t i = 0; i < n; ++i) ws.push_back((wchar_t) * (const uint16_t *)(r.data + st + i * 2));
				int a = 0, b = 0;
				if (Score(ws, a, b)) {
					std::string t = ToUtf8(ws);
					if (!t.empty() && t.size() <= 1400) out.emplace_back(r.base + (uint32_t)st, std::move(t));
				}
			}
			if (off == st) off += 2;
		}
	}
}

void ScanMB(const Region &r, std::vector<std::pair<uint32_t, std::string>> &out, uint32_t cp, int mode) {
	size_t i = 0;
	while (i + 1 < r.size) {
		if (!PageOk(r, i)) {
			size_t next = ((r.absOff + i) / kPageSize + 1) * kPageSize;
			i = next > r.absOff ? next - r.absOff : r.size;
			continue;
		}
		uint8_t b = r.data[i];
		if (!MbLead(b, mode)) { ++i; continue; }
		size_t st = i;
		while (i + 1 < r.size && PageOk(r, i)) {
			uint8_t l = r.data[i];
			if (MbLead(l, mode)) {
				uint8_t t = r.data[i + 1];
				if (!MbTrail(t, mode)) break;
				i += 2;
			} else if (l >= 0x20 && l <= 0x7E) ++i;
			else break;
			if ((i - st) > kMaxChars * 2) break;
		}
		size_t n = i - st;
		if (n >= 8) {
			std::wstring ws = DecodeMB(r.data + st, n, cp);
			int a = 0, b = 0;
			if (Score(ws, a, b)) {
				std::string t = ToUtf8(ws);
				if (!t.empty() && t.size() <= 1400) out.emplace_back(r.base + (uint32_t)st, std::move(t));
			}
		}
		if (i == st) ++i;
	}
}

void BuildPageMap(const uint8_t *base) {
	size_t pages = kRamSize / kPageSize;
	g_pageOk.assign(pages, 0);
	int okPages = 0, badPages = 0, noQuery = 0;
	for (size_t p = 0; p < pages; ++p) {
		const uint8_t *addr = base + p * kPageSize;
		MEMORY_BASIC_INFORMATION mbi;
		if (!VirtualQuery(addr, &mbi, sizeof(mbi))) { ++noQuery; continue; }
		if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) { ++badPages; continue; }
		uint8_t probe = 0;
		if (!SafeRead(addr, &probe, 1)) { ++badPages; continue; }
		g_pageOk[p] = 1;
		++okPages;
	}
	char b[160];
	snprintf(b, sizeof(b), " hostbase=%p ok=%d/%d bad=%d noquery=%d",
		(const void *)base, okPages, (int)pages, badPages, noQuery);
	static int lastOk = -1;
	if (okPages != lastOk) {
		lastOk = okPages;
		Log("[" + Stamp() + "] PAGEMAP" + std::string(b));
	}
}

const char *EncName(int e) {
	if (e == 0) return "utf16";
	if (e == 1) return "gbk";
	if (e == 2) return "sjis";
	return "big5";
}

std::string Stamp() {
	SYSTEMTIME st; GetLocalTime(&st);
	char b[32]; snprintf(b, sizeof(b), "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
	return std::string(b);
}

void DumpContext(const Region &r, uint32_t addr, int enc, const std::string &text) {
	if (g_rawCount >= 200) return;
	if (g_dumped.find(text) != g_dumped.end()) return;
	g_dumped.insert(text);
	++g_rawCount;
	size_t off = (size_t)(addr - r.base);
	size_t st = off > 256 ? off - 256 : 0;
	size_t len = 768;
	if (st >= r.size) return;
	if (st + len > r.size) len = r.size - st;

	std::string s;
	s += "=== RAW guest 0x" + Hex32(addr) + " enc=" + EncName(enc) + " dumps=" + std::to_string(g_rawCount) + " ===\n";
	s += "TEXT: " + text + "\n";
	for (size_t i = 0; i < len; i += 16) {
		char b[8];
		snprintf(b, sizeof(b), "%04X: ", (unsigned)(st + i));
		s += b;
		for (size_t j = 0; j < 16 && i + j < len; ++j) {
			char c[4];
			snprintf(c, sizeof(c), "%02X ", r.data[st + i + j]);
			s += c;
		}
		s += "\n";
	}
	// char-by-char to avoid unaligned reinterpret_cast
	std::wstring w16;
	size_t n16 = len / 2;
	for (size_t i = 0; i < n16; ++i) {
		uint16_t c = 0;
		memcpy(&c, r.data + st + i * 2, 2);
		w16.push_back((wchar_t)c);
	}
	s += "U16: " + ToUtf8(w16) + "\n";
	s += "GBK: " + ToUtf8(DecodeMB(r.data + st, len, 936)) + "\n";
	s += "BIG5: " + ToUtf8(DecodeMB(r.data + st, len, 950)) + "\n";
	AppendRaw(s);
}

void Feed(const Region &r, int enc, uint32_t addr, const std::string &raw) {
	std::string text = FixPlaceholders(raw);
	if (text.size() < 8) return;
	auto it = g_texts.find(text);
	if (it == g_texts.end()) {
		TextRec rec;
		rec.enc = enc; rec.text = text; rec.lastAddr = addr; rec.polls = 1; rec.announced = false;
		g_texts.emplace(text, rec);
		if (addr < g_textLo) g_textLo = addr;
		if (addr > g_textHi) g_textHi = addr;
		if (g_texts.size() > 4000) {
			for (auto i = g_texts.begin(); i != g_texts.end(); ) {
				if (!i->second.announced && i->second.polls < 2) i = g_texts.erase(i); else ++i;
				if (g_texts.size() <= 3000) break;
			}
		}
		return;
	}
	TextRec &rec = it->second;
	if (rec.polls < 100) ++rec.polls;
	// Same sentence showing up at a second host address means the game copied
	// it into a display/layout buffer. That copy is what the player is seeing.
	// Logged a few times per text only, as a probe for current-line detection.
	if (rec.announced && addr != rec.lastAddr && g_shiftLogged < 400) {
		if (rec.polls < 200) {
			Log("[" + Stamp() + "] SHIFT a=0x" + Hex32(rec.lastAddr) + "->0x" + Hex32(addr) +
				" | " + text);
			++g_shiftLogged;
		}
	}
	rec.lastAddr = addr;
	if (!rec.announced && rec.polls >= 2) {
		rec.announced = true;
		rec.enc = enc;
		Pending p{ enc, addr, text };
		g_pending.push_back(std::move(p));
	}
}

// Called once per scan pass, after every candidate of that pass went through
// Feed(). A quiet pass (1..3 new lines) is a real screen update; a burst is
// a whole script file landing in memory and gets recorded but not spoken.
void FlushPending(const Region &r, const char *phase) {
	if (g_pending.empty()) return;
	size_t n = g_pending.size();
	if (n > kBurstLimit) {
		Log("[" + Stamp() + "] BURST phase=" + std::string(phase) + " suppressed=" + std::to_string((int)n));
		g_pending.clear();
		return;
	}
	for (auto &p : g_pending) {
		if (p.addr < g_cleanLo) g_cleanLo = p.addr;
		if (p.addr > g_cleanHi) g_cleanHi = p.addr;
		Log("[" + Stamp() + "] LINE " + std::string(EncName(p.enc)) + " a=0x" + Hex32(p.addr) +
			" len=" + std::to_string(p.text.size()) + " | " + p.text);
		DumpContext(r, p.addr, p.enc, p.text);
		UI::Speak(p.text, UI::SpeechPriority::INTERRUPT);
	}
	g_pending.clear();
}

void ScanWindow(const Region &r, size_t s, size_t e) {
	Region w{ r.data + s, e - s, r.base + (uint32_t)s, r.absOff + s };
	std::vector<std::pair<uint32_t, std::string>> a, b, c, d;
	ScanU16(w, a);
	ScanMB(w, b, 936, 0);
	ScanMB(w, c, 932, 1);
	ScanMB(w, d, 950, 2);
	for (auto &x : a) Feed(w, 0, x.first, x.second);
	for (auto &x : b) Feed(w, 1, x.first, x.second);
	for (auto &x : c) Feed(w, 2, x.first, x.second);
	for (auto &x : d) Feed(w, 3, x.first, x.second);
}

bool BlockOk(size_t s, size_t e) {
	for (size_t p = s / kPageSize; p <= (e - 1) / kPageSize; ++p)
		if (p >= g_pageOk.size() || !g_pageOk[p]) return false;
	return true;
}

// --- snapshot / diff channel -------------------------------------------------
// Lets an outside script ask the probe (which already lives inside the process)
// to take a full 32MB snapshot of guest RAM, then to diff the next snapshot
// against it. Used to hunt for the script cursor: the interesting signal is a
// dword that moves forward inside RAM by a small amount when the player
// advances one message.
void TakeSnap(const Region &r, std::vector<uint8_t> &dst) {
	dst.assign(kRamSize, 0);
	for (size_t s = 0; s < r.size; s += kBlockSize) {
		size_t e = std::min(r.size, s + kBlockSize);
		if (!BlockOk(s, e)) continue;
		memcpy(dst.data() + s, r.data + s, e - s);
	}
}

int CompareSnap(const Region &r, const std::vector<uint8_t> &snap) {
	// Only values that point into the block of memory where text actually
	// lives can be the script cursor; anything else is code, JIT blocks or
	// unrelated bookkeeping.
	uint32_t lo = g_textLo == 0xFFFFFFFFu ? 0x08000000u : g_textLo;
	uint32_t hi = g_textHi == 0 ? 0x0A000000u : g_textHi + 0x1000u;
	Log("CUR range=0x" + Hex32(lo) + "-0x" + Hex32(hi));
	int n = 0;
	for (size_t s = 0; s < r.size; s += kBlockSize) {
		size_t e = std::min(r.size, s + kBlockSize);
		if (!BlockOk(s, e) || snap.size() < e) continue;
		for (size_t i = s; i + 4 <= e; i += 4) {
			uint32_t a = 0, b = 0;
			memcpy(&a, snap.data() + i, 4);
			memcpy(&b, r.data + i, 4);
			if (a == b) continue;
			if (a < lo || a >= hi || b < lo || b >= hi) continue;
			uint32_t d = b - a;
			if (d == 0 || d > 0x4000u) continue;
			Log("CUR addr=0x" + Hex32((uint32_t)(r.base + i)) + " 0x" + Hex32(a) +
				"->0x" + Hex32(b) + " d=0x" + Hex32(d));
			if (++n >= 400) return n;
		}
	}
	return n;
}

void Seed(const Region &r) {
	g_shadow.assign(kRamSize, 0);
	for (size_t s = 0; s < r.size; s += kBlockSize) {
		size_t e = std::min(r.size, s + kBlockSize);
		if (!BlockOk(s, e)) continue;
		memcpy(g_shadow.data() + s, r.data + s, e - s);
		ScanWindow(r, s, e);
	}
	FlushPending(r, "seed");
	Log("[" + Stamp() + "] SEED done texts=" + std::to_string((int)g_texts.size()));
}

void DiffPass(const Region &r) {
	int dirty = 0;
	for (size_t s = 0; s < r.size; s += kBlockSize) {
		size_t e = std::min(r.size, s + kBlockSize);
		if (!BlockOk(s, e)) continue;
		if (!memcmp(g_shadow.data() + s, r.data + s, e - s)) continue;
		memcpy(g_shadow.data() + s, r.data + s, e - s);
		++dirty;
		size_t ws = s > kPad ? s - kPad : 0;
		size_t we = std::min(r.size, e + kPad);
		ScanWindow(r, ws, we);
	}
	FlushPending(r, "diff");
	static DWORD lastDirty = 0;
	DWORD now = GetTickCount();
	if (now - lastDirty > 5000) {
		Log("[" + Stamp() + "] DIRTY blocks=" + std::to_string(dirty) + " texts=" + std::to_string((int)g_texts.size()));
		lastDirty = now;
	}
}

// Installs a log-only read memcheck over [lo, hi) plus a register-rich log format.
// ClearCache() is required: blocks compiled before the memcheck existed never
// re-check the ranges, so the watch would silently see nothing.
void InstallWatch(uint32_t lo, uint32_t hi) {
	g_breakpoints.AddMemCheck(lo, hi, MEMCHECK_READ, BREAK_ACTION_LOG);
	g_breakpoints.ChangeMemCheckLogFormat(lo, hi,
		"a0={a0} a1={a1} a2={a2} a3={a3} v0={v0} s0={s0} s1={s1} s2={s2} s3={s3} ra={ra} sp={sp}");
	if (MIPSComp::jit) {
		std::lock_guard<std::recursive_mutex> guard(MIPSComp::jitLock);
		MIPSComp::jit->ClearCache();
	}
	char diag[128];
	snprintf(diag, sizeof(diag), "[cmd] memchecks=%d cacheCleared=%d", (int)g_breakpoints.GetMemChecks().size(), MIPSComp::jit ? 1 : 0);
	Log(diag);
}

void Loop() {
	Log("=== TextProbe start: base=0x08000000 32MB poll=300ms v9 snap+diff ===");
	bool seeded = false;
	DWORD lastMap = 0, lastIdle = 0, lastCmd = 0;
	std::string cmdSeen;
	std::vector<uint8_t> snapA;
	while (g_running.load()) {
		if (!Memory::IsActive()) {
			DWORD t = GetTickCount();
			if (t - lastIdle > 10000) { Log("[" + Stamp() + "] IDLE no active game"); lastIdle = t; }
			Sleep(kPollMs);
			continue;
		}
		DWORD t = GetTickCount();
		const uint8_t *ram = Memory::GetPointer(kRamBase);
		if (!ram) { Sleep(kPollMs); continue; }
		++g_scanCount;
		if (!seeded || t - lastMap > kMapRefreshMs) { BuildPageMap(ram); lastMap = t; }
		Region r{ ram, kRamSize, kRamBase, 0 };
		// Command channel: E:\probe.cmd holds one line, e.g. "snapa 101" or
		// "snapb 102". Each new line is executed once; the tag makes repeats
		// distinguishable.
		if (t - lastCmd > 700) {
			lastCmd = t;
			std::ifstream f(ConvertUTF8ToWString(SpeechEngine::DebugPath("probe.cmd")).c_str());
			if (f) {
				std::string s;
				std::getline(f, s);
				if (!s.empty() && s != cmdSeen) {
					cmdSeen = s;
					if (s.rfind("snapa", 0) == 0) {
						TakeSnap(r, snapA);
						Log("[cmd] snapa stored " + s);
					} else if (s.rfind("snapb", 0) == 0) {
						if (snapA.empty()) {
							Log("[cmd] snapb no base snapshot");
						} else {
							int n = CompareSnap(r, snapA);
							Log("[cmd] snapb moves=" + std::to_string(n) + " " + s);
							snapA.clear();
						}
					} else if (s.rfind("watch ", 0) == 0) {
						// watch <lo-hex> <hi-hex>: log every distinct read of [lo,hi) with the reading PC.
						unsigned int wlo = 0, whi = 0;
						if (sscanf(s.c_str() + 5, "%x %x", &wlo, &whi) == 2 && whi > wlo) {
							InstallWatch(wlo, whi);
							char buf[128];
							snprintf(buf, sizeof(buf), "[cmd] watch read %08x-%08x", wlo, whi);
							Log(buf);
						} else {
							Log("[cmd] watch bad args: " + s);
						}
					} else if (s.rfind("unwatch ", 0) == 0) {
						unsigned int wlo = 0, whi = 0;
						if (sscanf(s.c_str() + 7, "%x %x", &wlo, &whi) == 2 && whi > wlo) {
							g_breakpoints.RemoveMemCheck(wlo, whi);
							Log("[cmd] unwatch " + s);
						}
					} else if (s.rfind("watchw ", 0) == 0) {
						// watchw <lo> <hi>: write-only watch, used to prove the memcheck path works at all.
						unsigned int wlo = 0, whi = 0;
						if (sscanf(s.c_str() + 7, "%x %x", &wlo, &whi) == 2 && whi > wlo) {
							g_breakpoints.AddMemCheck(wlo, whi, MEMCHECK_WRITE, BREAK_ACTION_LOG);
							if (MIPSComp::jit) {
								std::lock_guard<std::recursive_mutex> guard(MIPSComp::jitLock);
								MIPSComp::jit->ClearCache();
							}
							Log("[cmd] watchw write " + s);
						}
					} else if (s.rfind("hittest", 0) == 0) {
						FILE *lf = _wfopen(ConvertUTF8ToWString(SpeechEngine::DebugPath("watch.log")).c_str(), L"a");
						if (lf) { fprintf(lf, "SELFTEST from probe thread\n"); fclose(lf); Log("[cmd] selftest wrote watch.log"); }
						else { Log("[cmd] selftest FAILED to open watch.log"); }
					} else if (s.rfind("memlist", 0) == 0) {
						char buf[128];
						snprintf(buf, sizeof(buf), "[cmd] memchecks=%d", (int)g_breakpoints.GetMemChecks().size());
						Log(buf);
					} else if (s.rfind("unwatchall", 0) == 0) {
						g_breakpoints.ClearAllMemChecks();
						Log("[cmd] clear all memchecks " + s);
					} else if (s.rfind("watchfmt", 0) == 0) {
						// watchfmt <lo> <hi>: same as watch, plus register values in the log line.
						unsigned int wlo = 0, whi = 0;
						if (sscanf(s.c_str() + 8, "%x %x", &wlo, &whi) == 2 && whi > wlo) {
							InstallWatch(wlo, whi);
							char buf[128];
							snprintf(buf, sizeof(buf), "[cmd] watchfmt read %08x-%08x", wlo, whi);
							Log(buf);
						} else {
							Log("[cmd] watchfmt bad args: " + s);
						}
					} else if (s.rfind("watchtext", 0) == 0 || s.rfind("watchclean", 0) == 0) {
						bool clean = s.rfind("watchclean", 0) == 0;
						uint32_t blo = clean ? g_cleanLo : g_textLo;
						uint32_t bhi = clean ? g_cleanHi : g_textHi;
						char buf[160];
						if (blo == 0xFFFFFFFFu || bhi <= blo) {
							snprintf(buf, sizeof(buf), "[cmd] %s: no text box yet", s.c_str());
							Log(buf);
						} else {
							uint32_t lo = (blo > 0x08000040u) ? blo - 64 : 0x08000000u;
							uint32_t hi = (bhi < 0x09FFFFC0u) ? bhi + 64 : 0x0A000000u;
							InstallWatch(lo, hi);
							snprintf(buf, sizeof(buf), "[cmd] %s read %08x-%08x (%u bytes)", s.c_str(), lo, hi, hi - lo);
							Log(buf);
						}
					} else if (s.rfind("dumpreg ", 0) == 0) {
						// dumpreg <pclo> <pchi> <mipsreg>: snapshot memory at that register when a watch hit fires in the PC range.
						unsigned int dlo = 0, dhi = 0, dreg = 0;
						if (sscanf(s.c_str() + 8, "%x %x %u", &dlo, &dhi, &dreg) == 3 && dhi >= dlo && dreg < 32) {
							g_wlDumpPcLo = dlo;
							g_wlDumpPcHi = dhi;
							g_wlDumpReg = (int)dreg;
							g_wlDumpLen = 300;
							char buf[128];
							snprintf(buf, sizeof(buf), "[cmd] dumpreg pc %08x-%08x r%u", dlo, dhi, dreg);
							Log(buf);
						} else {
							Log("[cmd] dumpreg bad args: " + s);
						}
					} else if (s.rfind("dumpoff", 0) == 0) {
						g_wlDumpReg = -1;
						Log("[cmd] dumpreg off");
					} else if (s.rfind("dumphit", 0) == 0) {
						// dumphit: on every watch hit, snapshot memory around the hit address itself.
						g_wlDumpReg = -2;
						g_wlDumpLen = 300;
						Log("[cmd] dumphit on");
					}
				}
			}
		}
		if (!seeded) { Seed(r); seeded = true; } else DiffPass(r);
		Sleep(kPollMs);
	}
	Log("=== TextProbe stop ===");
}

}  // namespace

Stats GetStats() {
	Stats s;
	std::lock_guard<std::mutex> lock(g_logMutex);
	s.scans = g_scanCount.load();
	s.raw = g_rawCount;
	s.texts = (int)g_texts.size();
	for (auto it = g_texts.begin(); it != g_texts.end(); ++it)
		if (it->second.announced) s.announced++;
	return s;
}

void Start() { if (!g_running.exchange(true)) g_thread = std::thread(Loop); }
void Stop() { g_running.store(false); if (g_thread.joinable()) g_thread.join(); }

}  // namespace TextProbe




