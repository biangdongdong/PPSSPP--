// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "GPU/Common/TextDrawProbe.h"
#include "GPU/GPUDefinitions.h"
#include "GPU/GPUState.h"

#include "Common/Log.h"
#include "Common/Data/Encoding/Utf8.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/MemMap.h"
#include "Common/UI/Speech.h"
#include "Common/UI/SpeechEngine/Engine.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"
#include "GPU/Common/TextureDecoder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace TextDrawProbe {

static bool g_on = false;
static std::atomic<bool> g_synced{false};
static std::mutex g_lock;
static std::set<std::string> g_seen;
static int g_count = 0;
static const int kMaxLines = 6000;

static Path LogPath() {
	return Path(GetSysDirectory(DIRECTORY_PSP)) / "drawprobe.log";
}

const char *LogPathForDisplay() {
	// Static buffer, fine for a debug display.
	static std::string s;
	s = LogPath().ToVisualString();
	return s.c_str();
}

// ---------------------------------------------------------------------------
// The reader data folder and the OCR feed thread now live in
// Common/UI/SpeechEngine (EnginePaths / FeedBackend / Engine). This file keeps
// only the probe and vertex side; EnsureOcrFeed() stays as the boot entry point.
// ---------------------------------------------------------------------------
static bool g_feedStarted = false;

static void MaybeStartOcrFeed() {
	if (g_feedStarted)
		return;
	if (!getenv("PSPOCRFEED"))
		return;
	g_feedStarted = true;
	SpeechEngine::EnsureFeedEngine();
	INFO_LOG(Log::Common, "OCR speech feed started");
}

void EnsureOcrFeed() {
	MaybeStartOcrFeed();
}

void SetEnabled(bool on) {
	std::lock_guard<std::mutex> guard(g_lock);
	g_on = on;
	g_count = 0;
	g_seen.clear();
	INFO_LOG(Log::G3D, "TextDrawProbe enabled=%d log=%s", on ? 1 : 0, LogPath().ToVisualString().c_str());
	if (on)
		MaybeStartOcrFeed();
	if (on) {
		FILE *f = File::OpenCFile(LogPath(), "w");
		if (f) {
			fprintf(f, "# prim texaddr fmt boxminx boxminy boxmaxx boxmaxy umin umax vmin vmax nverts thru\n");
			fclose(f);
		}
	}
}

bool Enabled() {
	std::lock_guard<std::mutex> guard(g_lock);
	return g_on;
}

static int g_texDumped = 0;
static std::set<u64> g_dumpKeys;

// ---------------------------------------------------------------------------
// Line capture (stage 1): join tiles drawn back to back, stride 0x200, 32x32 CLUT4,
// into one line -> BMP + one log line. Record only, no speech yet.
// ---------------------------------------------------------------------------
static void WriteBmp32(const Path &path, const std::vector<u8> &rgba, int w, int h);

namespace {

const int kTileW = 32;
const int kTileH = 32;
const u32 kTileStep = 0x200;
const u64 kLineGapMs = 8;      // between frames >10ms, within a frame much less

std::vector<u8> g_capPix;
int g_capN = 0;
u32 g_capFirstAddr = 0;
u32 g_capLastAddr = 0;
u32 g_capClut = 0;
u64 g_capLastMs = 0;
int g_capSeq = 0;
// Line numbers restart at 1 on every launch; a per-run seed keeps
// the new session from overwriting the previous one's images.
static u32 g_capSeed = (u32)(time(nullptr) % 100000);
std::set<u64> g_capSigs;

// Every capture artefact of one run goes into 朗读数据\<游戏名>_<日期>\ so that
// a folder collected on the 3rd from game A is never mixed up with one from
// game B on the 5th. The game name comes from PSPOCRGAME, which the launcher
// fills with the ISO name; manual launches fall back to a neutral label.
// getenv() returns the ANSI form on Windows, so a Chinese game name arrives as
// GBK bytes and the folder ends up with a mojibake name. Read the wide
// environment instead and hand back UTF-8.
static std::string EnvUtf8(const wchar_t *wname) {
#if defined(_WIN32) && !defined(__MINGW32__)
	const wchar_t *w = _wgetenv(wname);
	if (!w || !*w)
		return std::string();
	return ConvertWStringToUTF8(std::wstring(w));
#else
	std::string narrow;
	for (const wchar_t *p = wname; *p; ++p)
		narrow.push_back(*p < 128 ? (char)*p : '?');
	const char *v = getenv(narrow.c_str());
	return (v && *v) ? std::string(v) : std::string();
#endif
}

static std::string SessionFolderName() {
	static std::string cached;
	if (!cached.empty())
		return cached;

	std::string game = EnvUtf8(L"PSPCAPGAME");
	if (game.empty())
		game = EnvUtf8(L"PSPOCRGAME");
	if (game.empty())
		game = "\xE6\x9C\xAA\xE5\x91\xBD\xE5\x90\x8D\xE6\xB8\xB8\xE6\x88\x8F";  // 未命名游戏

	// Windows forbids these in a name; a slash would also split the path.
	for (size_t i = 0; i < game.size(); i++) {
		char c = game[i];
		if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
			c == '"' || c == '<' || c == '>' || c == '|' || (unsigned char)c < 0x20)
			game[i] = '_';
	}
	while (!game.empty() && (game.back() == ' ' || game.back() == '.'))
		game.pop_back();
	// The launcher hands over the whole ISO base name, brackets and all; that is
	// what makes folders distinguishable, so keep as much as the path budget
	// allows (base path is already long, hence the 80 byte cap).
	if (game.size() > 80) {
		// Cut on a UTF-8 character boundary, never inside a multi-byte sequence.
		size_t cut = 80;
		while (cut > 0 && ((unsigned char)game[cut] & 0xC0) == 0x80)
			cut--;
		game.resize(cut);
	}
	while (!game.empty() && (game.back() == ' ' || game.back() == '.' || game.back() == '-'))
		game.pop_back();
	if (game.empty())
		game = "_";

	time_t t = time(nullptr);
	struct tm tmv = {};
#if defined(_WIN32)
	localtime_s(&tmv, &t);
#else
	localtime_r(&t, &tmv);
#endif
	char date[16];
	strftime(date, sizeof(date), "%Y-%m-%d", &tmv);

	cached = game + "_" + date;
	return cached;
}

// Resolves a bare name inside this run's session folder.
Path SessionPath(const char *name) {
	return Path(SpeechEngine::DataPath(SessionFolderName().c_str())) / name;
}

Path CapDirPath() {
	return SessionPath("game_text_bmp");
}

Path CapLogFilePath() {
	return SessionPath("game_text.log");
}

// Reference point for every capture timestamp. It has to be a file-scope
// constant: with a function-local static the first caller would initialise it,
// so the very first event always came out as t=0 and the whole timeline was
// relative to "the first text drawn" instead of to process start.
static const std::chrono::steady_clock::time_point g_t0 = std::chrono::steady_clock::now();

u64 NowMs() {
	using namespace std::chrono;
	return (u64)duration_cast<milliseconds>(steady_clock::now() - g_t0).count();
}

u64 CapSig() {
	u64 h = 1469598103934665603ULL;
	for (size_t i = 0; i < g_capPix.size(); i++) {
		h ^= (u64)g_capPix[i];
		h *= 1099511628211ULL;
	}
	return h;
}

void CapFlush(const char *reason) {
	if (g_capN < 4) {
		g_capPix.clear();
		g_capN = 0;
		return;
	}
	u64 sig = CapSig();
	int n = g_capN;
	u32 first = g_capFirstAddr;
	u32 last = g_capLastAddr;
	u32 clut = g_capClut;
	if (g_capSigs.insert(sig).second) {
		char name[64];
		snprintf(name, sizeof(name), "line_%04d_%u_%dch.bmp", ++g_capSeq, g_capSeed, n);
		WriteBmp32(CapDirPath() / name, g_capPix, n * kTileW, kTileH);
		FILE *f = File::OpenCFile(CapLogFilePath(), "a");
		if (f) {
			fprintf(f, "%s n=%d first=%08x last=%08x clut=%08x sig=%016llx why=%s\n",
				name, n, first, last, clut, (unsigned long long)sig, reason);
			fclose(f);
		}
	}
	g_capPix.clear();
	g_capN = 0;
}

// Called once per draw: settle the previous frame batch into one line.
void CapTick() {
	if (g_capN == 0) return;
	u64 now = NowMs();
	if (now - g_capLastMs > kLineGapMs) {
		CapFlush("gap");
	}
}

void CapTile(u32 texaddr, int fmt, u32 clut, int tw, int th, const std::vector<u8> &rgba) {
	if (fmt != 4 || tw != kTileW || th != kTileH) return;
	u64 now = NowMs();
	if (g_capN > 0) {
		if (now - g_capLastMs > kLineGapMs) {
			CapFlush("slow");
		} else if (texaddr != g_capLastAddr + kTileStep) {
			CapFlush("jump");
		}
	}
	if (g_capN == 0) {
		g_capFirstAddr = texaddr;
		g_capClut = clut;
		g_capPix.clear();
		g_capPix.reserve((size_t)kTileW * kTileH * 4 * 64);
	}
	if (g_capN >= 200) {
		CapFlush("toomany");
		g_capFirstAddr = texaddr;
		g_capClut = clut;
		g_capPix.clear();
	}
	g_capPix.insert(g_capPix.end(), rgba.begin(), rgba.end());
	g_capLastAddr = texaddr;
	g_capLastMs = now;
	g_capN++;
}

// ---------------------------------------------------------------------------
// Atlas-run capture: one draw call carries N quads whose UVs address a big
// CLUT4 glyph page. Each quad is one text run; composing them left-to-right
// gives the whole on-screen line. Record only at this stage.
// ---------------------------------------------------------------------------
struct CapQuad {
	float x0, u0, v0, u1, v1;
	float u0raw, u1raw, v0raw, v1raw, x1;
	float y0, y1;
	int tw, th;
	// UV comes from the game normalised against the *declared* texture width
	// (texsize register), not against bufw. Keep both: tw is the readable
	// width used for clipping, twDecl converts UV back to texels.
	int twDecl;
	// Each block remembers where its pixels came from, so a buffered line can
	// still be decoded after the draw that produced it has returned.
	u32 texaddr, clut;
	int rowBytes;
	int fmt;
};

static inline u32 TexelIndex(const u8 *src, int rowBytes, int fmt, int sx, int sy);

// One bitmap per draw event: the texels this quad pointed at, 1:1, no scaling.
// The reader side OCRs these to see a typewriter grow or a scroller slide; the
// probe itself makes no judgement about what the text is.
static void DumpEventBmp(const CapQuad &cq, const char *name) {
	if (!Memory::IsValidAddress(cq.texaddr) || !Memory::IsValidAddress(cq.clut)) return;
	const u8 *src = Memory::GetPointer(cq.texaddr);
	const u8 *clutp = Memory::GetPointer(cq.clut);
	if (!src || !clutp || cq.rowBytes <= 0) return;
	int sw = (int)ceilf(cq.u1 - cq.u0);
	int sh = (int)ceilf(cq.v1 - cq.v0);
	if (sw < 4 || sh < 4 || sw > 2048 || sh > 512) return;
	const int pad = 2;
	int w = sw + pad * 2, h = sh + pad * 2;
	std::vector<u8> out((size_t)w * h * 4, 0);
	int painted = 0;
	for (int y = 0; y < sh; y++) {
		int sy = (int)cq.v0 + y;
		if (sy < 0) sy = 0;
		if (sy >= cq.th) sy = cq.th - 1;
		for (int x = 0; x < sw; x++) {
			int sx = (int)cq.u0 + x;
			if (sx < 0) sx = 0;
			if (sx >= cq.tw) sx = cq.tw - 1;
			u32 idx = TexelIndex(src, cq.rowBytes, cq.fmt, sx, sy);
			u16 c = ((const u16 *)clutp)[idx];
			if ((c & 0x8000) == 0) continue;
			u8 *o = &out[((size_t)(y + pad) * w + (x + pad)) * 4];
			o[0] = (u8)((c & 0x1F) << 3);
			o[1] = (u8)(((c >> 5) & 0x1F) << 3);
			o[2] = (u8)(((c >> 10) & 0x1F) << 3);
			o[3] = 255;
			painted++;
		}
	}
	// Folder "事件图", spelled as UTF-8 byte escapes on purpose: a plain Chinese
	// literal in the source came out as a mojibake folder name on disk.
	Path dir = SessionPath("\xE4\xBA\x8B\xE4\xBB\xB6\xE5\x9B\xBE");  // 事件图
	Path full = dir / name;
	{
		FILE *dbg = File::OpenCFile(CapLogFilePath(), "a");
		if (dbg) {
			fprintf(dbg, "EVIMG %s %dx%d painted=%d -> %s\n", name, w, h, painted, full.ToVisualString().c_str());
			fclose(dbg);
		}
	}
	if (painted < 8) return;
	WriteBmp32(full, out, w, h);
}

// ---------------------------------------------------------------------------
// Text event stream.
//
// How a line of text reaches the screen differs per game: a typewriter adds one
// character at a time, a scroller slides the glyphs inside the texture, a bubble
// moves the whole box, a multi-line box paints several rows in one draw. None of
// that can be judged from a single draw, so this layer stops interpreting and
// only records what was drawn: when, where on screen, which texels, which
// texture. Grouping, line splitting and "when is this sentence finished" move to
// the reader side, where the whole time series is visible.
//
// One JSON object per quad, appended to the reader data folder as
// "text events.jsonl" (Chinese name, UTF-8 escapes: see DataPath call below).
// PSPCAPEV=0 turns it off.
// ---------------------------------------------------------------------------
// Whether the texture of the draw being logged has swizzling enabled. Blocks of
// 16x8 texels are interleaved in memory then; reading them as a plain bitmap
// gives plausible-looking but scrambled glyphs.
static int g_capSwizzled = 0;

static FILE *g_evFile = nullptr;
static bool g_evFirstOpen = true;
static std::map<u64, u64> g_evSeen;

static void LogTextEvents(const std::vector<CapQuad> &quads, u64 now) {
	const char *off = getenv("PSPCAPEV");
	if (off && off[0] == '0' && off[1] == 0) return;

	for (size_t i = 0; i < quads.size(); i++) {
		const CapQuad &q = quads[i];
		// Same quad repainted every frame must not flood the file, but any real
		// change (added character, scrolled UV, moved box) gets its own event.
		u64 key = ((u64)(q.texaddr & 0x0FFFFF) << 43) ^ ((u64)(q.clut & 0x0FFFFF) << 23) ^
			((u64)(int)(q.u0 * 4.0f) << 12) ^ ((u64)(int)(q.v0 * 4.0f) << 4) ^
			(u64)(int)(q.x0 * 2.0f) ^ ((u64)(int)(q.y0 * 2.0f) << 30);
		std::map<u64, u64>::iterator it = g_evSeen.find(key);
		if (it != g_evSeen.end() && now - it->second < 500u) {
			it->second = now;
			continue;
		}
		if (g_evSeen.size() > 20000) g_evSeen.clear();
		g_evSeen[key] = now;

		// The file name is written into the event itself: the index inside the
		// draw (i) is not the index the reader sees after grouping, so looking
		// the bitmap up by position silently misses.
		char imgName[64] = "";
		const char *imgOn = getenv("PSPCAPEVIMG");
		if (imgOn && imgOn[0] == '1') {
			snprintf(imgName, sizeof(imgName), "ev_%07llu_%02d.bmp", (unsigned long long)now, (int)i);
			DumpEventBmp(q, imgName);
		}

		if (!g_evFile) {
			// File "文本事件.jsonl", same UTF-8 escape rule as above.
			Path evPath = SessionPath("\xE6\x96\x87\xE6\x9C\xAC\xE4\xBA\x8B\xE4\xBB\xB6.jsonl");  // 文本事件.jsonl
			g_evFile = File::OpenCFile(evPath, g_evFirstOpen ? "w" : "a");
			g_evFirstOpen = false;
			if (!g_evFile) return;
		}
		fprintf(g_evFile,
			"{\"t\":%llu,\"tex\":\"%08x\",\"clut\":\"%08x\",\"fmt\":%d,\"rb\":%d,"
			"\"img\":\"%s\",\"tw\":%d,\"twd\":%d,\"th\":%d,\"sw\":%d,\"x0\":%.1f,\"x1\":%.1f,\"y0\":%.1f,\"y1\":%.1f,"
			"\"u0\":%.4f,\"u1\":%.4f,\"v0\":%.4f,\"v1\":%.4f}\n",
			(unsigned long long)now, q.texaddr, q.clut, q.fmt, q.rowBytes, imgName,
			q.tw, q.twDecl, q.th, g_capSwizzled, q.x0, q.x1, q.y0, q.y1,
			q.u0raw, q.u1raw, q.v0raw, q.v1raw);
	}
	if (g_evFile) fflush(g_evFile);
}

// Stride calibration. The log already shows contradictions (bufw=160 with
// tw=256, bufw=0 with tw=2048), so the byte stride per row cannot be trusted
// from the registers alone. Decode the same texture at three candidate strides
// and let the eye pick: whichever one shows whole glyphs is the real stride.
void DumpStrideProbe(u32 texaddr, u32 clut, int tw, int th, int bufw) {
	if (!getenv("PSPCAPVERT")) return;
	if (!Memory::IsValidAddress(texaddr) || !Memory::IsValidAddress(clut)) return;
	const u8 *src = Memory::GetPointer(texaddr);
	const u8 *clutp = Memory::GetPointer(clut);
	if (!src || !clutp) return;
	if (tw <= 0 || th <= 0 || tw > 2048 || th > 512) return;
	if ((size_t)tw * th > 64u * 1024u * 1024u) return;

	char tag[64];
	snprintf(tag, sizeof(tag), "%08x_%dx%d_b%d", texaddr, tw, th, bufw);
	int strides[3];
	strides[0] = tw / 2;               // natural, no padding
	strides[1] = bufw / 2;             // bufw read as texels
	strides[2] = bufw * 2;             // bufw read as 16-bit words
	const char *names[3] = { "nat", "bufw2", "bufwX2" };
	for (int k = 0; k < 3; k++) {
		int stride = strides[k];
		if (stride <= 0) continue;
		std::vector<u8> out((size_t)tw * th * 4, 0);
		for (int y = 0; y < th; y++) {
			const u8 *row = src + (size_t)y * stride;
			for (int x = 0; x < tw; x++) {
				u8 b = row[x >> 1];
				u8 idx = (x & 1) ? (u8)(b >> 4) : (u8)(b & 0x0F);
				u16 c = ((const u16 *)clutp)[idx];
				u8 *o = &out[((size_t)y * tw + x) * 4];
				if ((c & 0x8000) == 0) continue;
				o[0] = (u8)((c & 0x1F) << 3);
				o[1] = (u8)(((c >> 5) & 0x1F) << 3);
				o[2] = (u8)(((c >> 10) & 0x1F) << 3);
				o[3] = 255;
			}
		}
		char name[128];
		snprintf(name, sizeof(name), "sp_%s_%s.bmp", tag, names[k]);
		WriteBmp32(SessionPath("stride_probe") / name, out, tw, th);
	}
}

u64 DrawSig(u32 texaddr, const TransformedVertex *verts, int count) {
	u64 h = 0x9E3779B97F4A7C15ULL ^ texaddr;
	for (int i = 0; i < count; i++) {
		const TransformedVertex &v = verts[i];
		h ^= (u64)(int)(v.u * 65536.0f) * 2654435761ULL;
		h ^= (u64)(int)(v.v * 65536.0f);
		h ^= (u64)(int)(v.x * 16.0f) << 7;
		h ^= (u64)(int)(v.y * 16.0f) << 13;
		h *= 1099511628211ULL;
	}
	return h;
}

u64 g_drawSig = 0;

// ---------------------------------------------------------------------------
// Line accumulator.
//
// One visual line reaches us as several draws: the game paints a chunk, then
// another chunk further right, and some games repaint the same chunk every
// frame. Emitting one image per draw therefore cuts sentences in half -- the
// save prompt read "存档不存" while the screen said "存档不存在。". Buffer the
// blocks by vertical band and emit one image per line instead.
// ---------------------------------------------------------------------------
struct LineAcc {
	std::vector<CapQuad> blocks;
	u64 lastMs = 0;
	float yTop = 0.0f;
	u32 texaddr = 0;
	u32 clut = 0;
	int rowBytes = 0;
};
static LineAcc g_acc;

// Palette index of one texel. CLUT4 packs two texels per byte, CLUT8 one per
// byte, CLUT16/32 index directly.
static inline u32 TexelIndex(const u8 *src, int rowBytes, int fmt, int sx, int sy) {
	const u8 *row = src + (size_t)sy * rowBytes;
	switch (fmt) {
	case 4: {
		u8 b = row[sx >> 1];
		return (sx & 1) ? (u32)(b >> 4) : (u32)(b & 0x0F);
	}
	case 5:
		return row[sx];
	case 6:
		return ((const u16 *)row)[sx];
	case 7:
		return ((const u32 *)row)[sx];
	}
	return 0;
}

static void ComposeAndWrite(std::vector<CapQuad> &blocks) {
	if (blocks.empty()) return;
	std::sort(blocks.begin(), blocks.end(), [](const CapQuad &a, const CapQuad &b) { return a.x0 < b.x0; });
	float minX = blocks[0].x0, maxX = blocks[0].x1;
	float minY = blocks[0].y0, maxY = blocks[0].y1;
	for (size_t i = 1; i < blocks.size(); i++) {
		if (blocks[i].x0 < minX) minX = blocks[i].x0;
		if (blocks[i].x1 > maxX) maxX = blocks[i].x1;
		if (blocks[i].y0 < minY) minY = blocks[i].y0;
		if (blocks[i].y1 > maxY) maxY = blocks[i].y1;
	}
	// Compose in source-texel space (1 texel = 1 pixel); the screen rectangle
	// only supplies the scale factor and the relative placement.
	float scale = 1.0f;
	{
		std::vector<float> ratios;
		for (size_t i = 0; i < blocks.size(); i++) {
			float dw = blocks[i].x1 - blocks[i].x0;
			float sw = blocks[i].u1 - blocks[i].u0;
			if (dw > 1.0f && sw > 1.0f) ratios.push_back(sw / dw);
		}
		if (!ratios.empty()) {
			std::sort(ratios.begin(), ratios.end());
			scale = ratios[ratios.size() / 2];
		}
		if (scale < 0.5f) scale = 0.5f;
		if (scale > 8.0f) scale = 8.0f;
	}
	int lineW = (int)ceilf((maxX - minX) * scale) + 2;
	int lineH = (int)ceilf((maxY - minY) * scale) + 2;
	if (lineW < 12 || lineH < 8 || lineW > 8192 || lineH > 512) return;

	std::vector<u8> line((size_t)lineW * lineH * 4, 0);
	int painted = 0;
	for (size_t i = 0; i < blocks.size(); i++) {
		const CapQuad &cq = blocks[i];
		if (!Memory::IsValidAddress(cq.texaddr) || !Memory::IsValidAddress(cq.clut)) continue;
		const u8 *src = Memory::GetPointer(cq.texaddr);
		const u8 *clutp = Memory::GetPointer(cq.clut);
		if (!src || !clutp || cq.rowBytes <= 0) continue;
		int dstX = (int)floorf((cq.x0 - minX) * scale + 0.5f) + 1;
		int dstY = (int)floorf((cq.y0 - minY) * scale + 0.5f) + 1;
		int sw = (int)ceilf(cq.u1 - cq.u0);
		int sh = (int)ceilf(cq.v1 - cq.v0);
		if (sw < 1 || sh < 1) continue;
		painted++;
		for (int y = 0; y < sh; y++) {
			int ty = dstY + y;
			if (ty < 0 || ty >= lineH) continue;
			int sy = (int)cq.v0 + y;
			if (sy < 0) sy = 0;
			if (sy >= cq.th) sy = cq.th - 1;
			for (int x = 0; x < sw; x++) {
				int tx = dstX + x;
				if (tx < 0 || tx >= lineW) continue;
				int sx = (int)cq.u0 + x;
				if (sx < 0) sx = 0;
				if (sx >= cq.tw) sx = cq.tw - 1;
				u32 idx = TexelIndex(src, cq.rowBytes, cq.fmt, sx, sy);
				u16 c = ((const u16 *)clutp)[idx];
				if ((c & 0x8000) == 0) continue;  // keep the background transparent
				u8 *o = &line[((size_t)ty * lineW + tx) * 4];
				o[0] = (u8)((c & 0x1F) << 3);
				o[1] = (u8)(((c >> 5) & 0x1F) << 3);
				o[2] = (u8)(((c >> 10) & 0x1F) << 3);
				o[3] = 255;
			}
		}
	}
	if (painted == 0) return;

	u64 pixSig = 1469598103934665603ULL;
	for (size_t i = 0; i < line.size(); i += 7) {
		pixSig ^= (u64)line[i];
		pixSig *= 1099511628211ULL;
	}
	if (!g_capSigs.insert(pixSig).second) return;

	char name[64];
	snprintf(name, sizeof(name), "line_%04d_%u_%dq_tx.bmp", ++g_capSeq, g_capSeed, (int)blocks.size());
	WriteBmp32(CapDirPath() / name, line, lineW, lineH);
	FILE *f = File::OpenCFile(CapLogFilePath(), "a");
	if (f) {
		fprintf(f, "%s quads=%d y=%.0f h=%d w=%d sig=%016llx\n",
			name, (int)blocks.size(), minY, lineH, lineW, (unsigned long long)pixSig);
		fclose(f);
	}
}

static void EmitAcc() {
	if (g_acc.blocks.empty()) return;
	std::vector<CapQuad> blocks;
	blocks.swap(g_acc.blocks);
	ComposeAndWrite(blocks);
	g_acc.yTop = 0.0f;
	g_acc.texaddr = 0;
	g_acc.clut = 0;
	g_acc.rowBytes = 0;
}

static void FlushIfStale() {
	if (g_acc.blocks.empty()) return;
	if (NowMs() - g_acc.lastMs > 300u) EmitAcc();
}

void CapDraw(u32 texaddr, int fmt, u32 clut, int tw, int th, const TransformedVertex *verts, int count,
	float scrMinX, float scrMinY, float scrMaxX, float scrMaxY) {
	// CLUT4/8/16/32 all carry palettized glyphs; other formats are direct
	// colour pictures and never hold a font sheet. A sheet bigger than 64K
	// texels is a background image, not text.
	if (fmt < 4 || fmt > 7 || tw < 16 || th < 8) return;
	if ((size_t)tw * th > 64u * 1024u) return;
	if (count < 12 || (count % 6) != 0) return;
	u64 sig = DrawSig(texaddr, verts, count);
	// Calibration aid: dump the raw vertices of every text draw so the UV to
	// screen mapping can be derived from real numbers instead of guessed.
	if (getenv("PSPCAPVERT")) {
		FILE *cf = File::OpenCFile(SessionPath("cap_verts.log"), "a");
		if (cf) {
			fprintf(cf, "DRAW tex=%08x ~%dx%d clut=%08x count=%d scr=%.1f,%.1f,%.1f,%.1f\n",
				texaddr, tw, th, clut, count, scrMinX, scrMinY, scrMaxX, scrMaxY);
			for (int i = 0; i < count; i++)
				fprintf(cf, "  v%02d x=%.2f y=%.2f z=%.4f u=%.4f v=%.4f\n",
					i, verts[i].x, verts[i].y, verts[i].z, verts[i].u, verts[i].v);
			fclose(cf);
		}
	}
	if (getenv("PSPVERTDUMP") && count >= 24) {
		FILE *vf = File::OpenCFile(SessionPath("game_text_verts.log"), "a");
		if (vf) {
			fprintf(vf, "DRAW tex=%08x %dx%d count=%d\n", texaddr, tw, th, count);
			for (int i = 0; i < count; i++)
				fprintf(vf, "  v%02d x=%.1f y=%.1f u=%.4f v=%.4f\n", i, verts[i].x, verts[i].y, verts[i].u, verts[i].v);
			fclose(vf);
		}
	}
	g_drawSig = sig;
	if (!Memory::IsValidAddress(texaddr) || !Memory::IsValidAddress(clut)) return;
	const u8 *src = Memory::GetPointer(texaddr);
	const u8 *clutp = Memory::GetPointer(clut);
	if (!src || !clutp) return;

	std::vector<CapQuad> quads;
	int nq = count / 6;
	int bufw = (int)(gstate.texbufwidth[0] & 0x7FF);
	// bufw is texels-per-row, not words. Calibrated on 2026-11-30: decoding the
	// same 256x32 CLUT4 sheet at tw/2 gave smeared strokes, at bufw/2 it read
	// "chun dang bu cun zai" cleanly. When bufw is 0 the register is unset, so
	// fall back to the natural width.
	// UVs are normalized against the *declared* texture width, so they must be
	// scaled by that number. bufw only limits how many texels one row can hold,
	// it must never replace the width used for the UV maths -- doing so sampled
	// 90 of 144 texels and turned "存档不存在。" into "存档不存".
	const int twDecl = tw;
	const int twValid = (bufw > 0 && bufw < tw) ? bufw : tw;
	// Bytes per row depends on the palette depth; bufw is texels in every case.
	int bpp = (fmt == 4) ? 4 : (fmt == 5) ? 8 : (fmt == 6) ? 16 : 32;
	int rowBytes = (bufw > 0) ? (bufw * bpp / 8) : (twValid * bpp / 8);
	if (rowBytes <= 0) return;
	for (int q = 0; q < nq; q++) {
		const TransformedVertex *v = verts + q * 6;
		float minU = 1e9f, maxU = -1e9f, minV = 1e9f, maxV = -1e9f, minX = 1e9f, maxX = -1e9f;
	float minY = 1e9f, maxY = -1e9f;
		for (int i = 0; i < 6; i++) {
			if (v[i].u < minU) minU = v[i].u;
			if (v[i].u > maxU) maxU = v[i].u;
			if (v[i].v < minV) minV = v[i].v;
			if (v[i].v > maxV) maxV = v[i].v;
			if (v[i].x < minX) minX = v[i].x;
			if (v[i].x > maxX) maxX = v[i].x;
			if (v[i].y < minY) minY = v[i].y;
			if (v[i].y > maxY) maxY = v[i].y;
		}
		int x0 = (int)floorf(minU * twDecl), x1 = (int)ceilf(maxU * twDecl);
		int y0 = (int)floorf(minV * th), y1 = (int)ceilf(maxV * th);
		if (x0 < 0) x0 = 0;
		if (y0 < 0) y0 = 0;
		if (x1 > twValid) x1 = twValid;
		if (y1 > th) y1 = th;
		if (x1 - x0 < 4 || y1 - y0 < 4) continue;
		CapQuad cq;
		cq.x0 = minX; cq.u0 = (float)x0; cq.u1 = (float)x1; cq.v0 = (float)y0; cq.v1 = (float)y1;
		cq.y0 = minY; cq.y1 = maxY;
		cq.u0raw = minU; cq.u1raw = maxU; cq.v0raw = minV; cq.v1raw = maxV;
		cq.x1 = maxX;
		cq.tw = twValid; cq.th = th; cq.twDecl = twDecl;
		cq.texaddr = texaddr; cq.clut = clut; cq.rowBytes = rowBytes; cq.fmt = fmt;
		quads.push_back(cq);
	}
	if (quads.size() < 2) return;
	// Real numbers from a live draw: texture 256x32, UV span 0.5625x0.9688
	// (144x31 texels) but the quad only covers ~80x19 px on screen, so the
	// source rect has to be scaled down. The same rect is also issued several
	// times with a 1 px offset; dedupe on x AND y or those copies stack into
	// noise.
	std::sort(quads.begin(), quads.end(), [](const CapQuad &a, const CapQuad &b) {
		if (a.x0 != b.x0) return a.x0 < b.x0;
		return a.y0 < b.y0;
	});
	std::vector<CapQuad> placed;
	placed.reserve(quads.size());
	for (size_t i = 0; i < quads.size(); i++) {
		const CapQuad &cq = quads[i];
		if (cq.x1 - cq.x0 < 2.0f || cq.y1 - cq.y0 < 2.0f) continue;
		bool dup = false;
		for (size_t j = 0; j < placed.size(); j++) {
			if (fabsf(placed[j].x0 - cq.x0) < 1.5f && fabsf(placed[j].x1 - cq.x1) < 1.5f &&
				fabsf(placed[j].y0 - cq.y0) < 1.5f && fabsf(placed[j].y1 - cq.y1) < 1.5f &&
				fabsf(placed[j].u0 - cq.u0) < 0.5f && fabsf(placed[j].v0 - cq.v0) < 0.5f) {
				dup = true;
				break;
			}
		}
		if (!dup)
			placed.push_back(cq);
	}
	if (placed.empty()) return;
	DumpStrideProbe(texaddr, clut, tw, th, bufw);
	LogTextEvents(placed, NowMs());
	FlushIfStale();

	float yTop = placed[0].y0;
	for (size_t i = 1; i < placed.size(); i++)
		if (placed[i].y0 < yTop) yTop = placed[i].y0;
	u64 now = NowMs();
	if (!g_acc.blocks.empty() &&
		(fabsf(yTop - g_acc.yTop) > 8.0f || placed[0].texaddr != g_acc.texaddr || (now - g_acc.lastMs) > 300u)) {
		EmitAcc();
	}
	if (g_acc.blocks.empty()) {
		g_acc.yTop = yTop;
		g_acc.texaddr = placed[0].texaddr;
		g_acc.clut = placed[0].clut;
		g_acc.rowBytes = placed[0].rowBytes;
	}
	g_acc.lastMs = now;
	for (size_t i = 0; i < placed.size(); i++) {
		const CapQuad &cq = placed[i];
		bool dup = false;
		for (size_t j = 0; j < g_acc.blocks.size(); j++) {
			const CapQuad &e = g_acc.blocks[j];
			if (fabsf(e.u0 - cq.u0) < 1.5f && fabsf(e.v0 - cq.v0) < 1.5f &&
				fabsf(e.u1 - cq.u1) < 1.5f && fabsf(e.x0 - cq.x0) < 3.0f) {
				dup = true;
				break;
			}
		}
		if (!dup) g_acc.blocks.push_back(cq);
	}
	if (g_acc.blocks.size() > 400) EmitAcc();
	return;
}

}  // namespace

static void WriteBmp32(const Path &path, const std::vector<u8> &rgba, int w, int h) {
	File::CreateFullPath(path.NavigateUp());
	FILE *f = File::OpenCFile(path, "wb");
	if (!f) return;
	int rowBytes = w * 4;
	int dataSize = rowBytes * h;
	u8 hdr[54] = { 0 };
	hdr[0] = 'B'; hdr[1] = 'M';
	u32 total = 54 + dataSize;
	memcpy(hdr + 2, &total, 4);
	u32 off = 54;
	memcpy(hdr + 10, &off, 4);
	u32 ihs = 40;
	memcpy(hdr + 14, &ihs, 4);
	int wv = w, hv = -h;  // negative height = top-down
	memcpy(hdr + 18, &wv, 4);
	memcpy(hdr + 22, &hv, 4);
	u16 planes = 1, bpp = 32;
	memcpy(hdr + 26, &planes, 2);
	memcpy(hdr + 28, &bpp, 2);
	memcpy(hdr + 34, &dataSize, 4);
	fwrite(hdr, 1, 54, f);
	fwrite(rgba.data(), 1, (size_t)dataSize, f);
	fclose(f);
}

static void DecodeOne(u32 texaddr, int fmt, u32 clut, int tw, int th) {
	if (!getenv("PSPTEXDEC")) return;
	if (g_texDumped >= 4096) return;
	if (tw <= 0 || th <= 0 || tw > 4096 || th > 4096) return;
	if (!Memory::IsValidAddress(texaddr) || (size_t)tw * th > 32u * 1024u * 1024u) return;
	const u8 *src = Memory::GetPointer(texaddr);
	if (!src) return;
	// Key on address + content fingerprint: VRAM tiles get reused, and a reused
	// address with new glyph pixels must still be dumped.
	{
		size_t total = (size_t)tw * th;
		if (fmt == 4 || fmt == 5 || fmt == 6) total *= 2;
		size_t n = total < 1024 ? total : 1024;
		u64 fp = 1469598103934665603ULL;
		for (size_t i = 0; i < n; i++) {
			fp ^= (u64)src[i];
			fp *= 1099511628211ULL;
		}
		u64 key = ((u64)texaddr << 24) ^ (fp & 0xFFFFFFULL) ^ (fp >> 40);
		std::lock_guard<std::mutex> guard(g_lock);
		if (!g_dumpKeys.insert(key).second) return;
	}
	std::vector<u8> out((size_t)tw * th * 4, 0);
	const u8 *clutp = nullptr;
	if (fmt == 4 || fmt == 5 || fmt == 6 || fmt == 7) {
		if (!Memory::IsValidAddress(clut)) return;
		clutp = Memory::GetPointer(clut);
		if (!clutp) return;
	}
	for (int y = 0; y < th; y++) {
		for (int x = 0; x < tw; x++) {
			u8 *o = &out[((size_t)y * tw + x) * 4];
			if (fmt == 5) {
				u8 idx = src[(size_t)y * tw + x];
				u16 c = ((const u16 *)clutp)[idx];
				o[0] = (u8)((c & 0x1F) << 3); o[1] = (u8)(((c >> 5) & 0x1F) << 3);
				o[2] = (u8)(((c >> 10) & 0x1F) << 3); o[3] = (c & 0x8000) ? 255 : 0;
			} else if (fmt == 4) {
				u8 b = src[(size_t)y * (tw / 2) + (x >> 1)];
				u8 idx = (x & 1) ? (b >> 4) : (b & 0xF);
				u16 c = ((const u16 *)clutp)[idx];
				o[0] = (u8)((c & 0x1F) << 3); o[1] = (u8)(((c >> 5) & 0x1F) << 3);
				o[2] = (u8)(((c >> 10) & 0x1F) << 3); o[3] = (c & 0x8000) ? 255 : 0;
			} else if (fmt == 0 || fmt == 1 || fmt == 2) {
				u16 c = ((const u16 *)src)[(size_t)y * tw + x];
				if (fmt == 0) {
					o[0] = (u8)((c & 0x1F) << 3); o[1] = (u8)(((c >> 5) & 0x3F) << 2); o[2] = (u8)(((c >> 11) & 0x1F) << 3); o[3] = 255;
				} else if (fmt == 1) {
					o[0] = (u8)((c & 0x1F) << 3); o[1] = (u8)(((c >> 5) & 0x1F) << 3); o[2] = (u8)(((c >> 10) & 0x1F) << 3); o[3] = (c & 0x8000) ? 255 : 0;
				} else {
					o[0] = (u8)(((c >> 12) & 0xF) << 4); o[1] = (u8)(((c >> 8) & 0xF) << 4); o[2] = (u8)(((c >> 4) & 0xF) << 4); o[3] = (u8)((c & 0xF) << 4);
				}
			} else if (fmt == 3) {
				const u8 *s4 = src + ((size_t)y * tw + x) * 4;
				o[0] = s4[2]; o[1] = s4[1]; o[2] = s4[0]; o[3] = s4[3];
			} else {
				return;
			}
		}
	}
	char name[96];
	snprintf(name, sizeof(name), "tex_%08x_%d_%dx%d.bmp", texaddr, fmt, tw, th);
	g_texDumped++;
	WriteBmp32(Path(GetSysDirectory(DIRECTORY_PSP)) / "texdec" / name, out, tw, th);
	INFO_LOG(Log::G3D, "TextDrawProbe decoded %s", name);
	CapTile(texaddr, fmt, clut, tw, th, out);
}

void OnDraw(int prim, const TransformedVertex *verts, int count, bool throughMode) {
	if (count <= 0 || !verts) return;
	// The texture dump option is the single cross-platform switch: when textures
	// are being dumped we also record where each draw lands on screen.
	if (!g_synced.load()) {
		SetEnabled(g_Config.bSaveNewTextures);
		g_synced.store(true);
	}
	{
		std::lock_guard<std::mutex> guard(g_lock);
		if (!g_on || g_count >= kMaxLines) return;
	}
	CapTick();

	float minX = 1e9f, maxX = -1e9f, minY = 1e9f, maxY = -1e9f;
	float minU = 1e9f, maxU = -1e9f, minV = 1e9f, maxV = -1e9f;
	for (int i = 0; i < count; i++) {
		const TransformedVertex &v = verts[i];
		if (v.x < minX) minX = v.x;
		if (v.x > maxX) maxX = v.x;
		if (v.y < minY) minY = v.y;
		if (v.y > maxY) maxY = v.y;
		if (v.u < minU) minU = v.u;
		if (v.u > maxU) maxU = v.u;
		if (v.v < minV) minV = v.v;
		if (v.v > maxV) maxV = v.v;
	}

	// Skip degenerate quads.
	if (maxX - minX < 2.0f || maxY - minY < 2.0f) return;

	u32 texaddr = gstate.getTextureAddress(0);
	int fmt = (int)gstate.getTextureFormat();
	g_capSwizzled = gstate.isTextureSwizzled() ? 1 : 0;
	u32 clut = gstate.getClutAddress();
	int tw = gstate.getTextureWidth(0);
	int th = gstate.getTextureHeight(0);

	char key[160];
	snprintf(key, sizeof(key), "%08x|%d|%d,%d,%d,%d|%.3f,%.3f,%.3f,%.3f",
		texaddr, prim,
		(int)minX, (int)minY, (int)maxX, (int)maxY,
		minU, maxU, minV, maxV);

	CapDraw(texaddr, fmt, clut, tw, th, verts, count, minX, minY, maxX, maxY);

	bool dumped = false;
	{
		std::lock_guard<std::mutex> guard(g_lock);
		if (!g_on || g_count >= kMaxLines) {
			// nothing
		} else if (g_seen.insert(std::string(key)).second) {
			g_count++;
			FILE *f = File::OpenCFile(LogPath(), "a");
			if (f) {
				fprintf(f, "%d %08x %d %dx%d clut=%08x %.0f %.0f %.0f %.0f %.3f %.3f %.3f %.3f %d %d tmode=%08x\n",
					prim, texaddr, fmt, tw, th, clut, minX, minY, maxX, maxY, minU, maxU, minV, maxV, count, throughMode ? 1 : 0, (unsigned)gstate.texmode);
				fclose(f);
			}
			dumped = true;
		}
	}
	if (dumped) DecodeOne(texaddr, fmt, clut, tw, th);
}
int DumpCount() { return g_texDumped; }

}  // namespace TextDrawProbe





