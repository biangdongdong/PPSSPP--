#include "stdafx.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include "Common/Data/Encoding/Utf8.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"
#include "Core/HLE/sceCtrl.h"
#include "Windows/VirtualPad.h"

namespace VirtualPad {
namespace {

const int kHoldDefaultMs = 120;
const int kTickMs = 20;

std::thread g_thread;

// Fallback guard: a namespace-scope std::thread that is still joinable when the
// process exits makes std::thread::~thread call std::terminate -> abort(), which
// surfaces as 0xC0000409 (FAST_FAIL_FATAL_APP_EXIT) and leaves a zombie process
// behind. Declared after g_thread, so it is destroyed before it, and it joins
// the worker on any exit path that never reached VirtualPad::Stop().
struct ThreadGuard {
	~ThreadGuard() { VirtualPad::Stop(); }
};
ThreadGuard g_threadGuard;

std::atomic<bool> g_running{ false };
std::atomic<u32> g_bits{ 0 };
std::atomic<u64> g_holdUntil{ 0 };
std::atomic<u32> g_autoBits{ 0 };
std::atomic<int> g_autoInterval{ 0 };

// Command and log files live in "<exe dir>\调试数据", never on a fixed drive, so
// the whole package can be copied to another machine unchanged.
std::string CmdPath() { return SpeechEngine::DebugPath("vpad.cmd"); }
std::string LogPath() { return SpeechEngine::DebugPath("vpad.log"); }

void LogLine(const std::string &s) {
	FILE *f = File::OpenCFile(Path(LogPath()), "ab");
	if (!f) return;
	fputs(s.c_str(), f);
	fputc('\n', f);
	fclose(f);
}

std::string ReadAll(const std::string &path) {
	FILE *f = File::OpenCFile(Path(path), "rb");
	if (!f) return std::string();
	std::string s;
	char buf[512];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		s.append(buf, n);
	fclose(f);
	return s;
}

std::string Stamp() {
	SYSTEMTIME st; GetLocalTime(&st);
	char b[32];
	snprintf(b, sizeof(b), "%02d:%02d:%02d", st.wHour, st.wMinute, st.wSecond);
	return std::string(b);
}

void Apply(u32 mask) {
	// Set the requested user bits and clear every other user bit, so a stale
	// press can never stick.
	__CtrlUpdateButtons(mask & CTRL_MASK_USER, (~mask) & CTRL_MASK_USER);
}

void HandleCommand(const std::string &line) {
	char verb[32] = { 0 };
	char name[32] = { 0 };
	int arg = 0;
	if (sscanf_s(line.c_str(), "%31s %31s %d", verb, (unsigned)sizeof(verb),
		name, (unsigned)sizeof(name), &arg) < 1)
		return;
	u64 now = GetTickCount64();
	if (!strcmp(verb, "stop")) {
		g_bits = 0; g_autoBits = 0; g_autoInterval = 0;
		Apply(0);
		LogLine("[" + Stamp() + "] vpad stop");
		return;
	}
	if (!strcmp(verb, "press")) {
		u32 bit = BitFromName(name);
		if (!bit) { LogLine("[" + Stamp() + "] vpad press: unknown button '" + std::string(name) + "'"); return; }
		if (arg <= 0) arg = kHoldDefaultMs;
		g_bits = bit;
		g_holdUntil = now + (u64)arg;
		LogLine("[" + Stamp() + "] vpad press " + std::string(name) + " hold=" + std::to_string(arg) + "ms");
		return;
	}
	if (!strcmp(verb, "auto")) {
		u32 bit = BitFromName(name);
		if (!bit) { LogLine("[" + Stamp() + "] vpad auto: unknown button '" + std::string(name) + "'"); return; }
		if (arg <= 0) arg = 2500;
		g_autoBits = bit;
		g_autoInterval = arg;
		LogLine("[" + Stamp() + "] vpad auto " + std::string(name) + " every " + std::to_string(arg) + "ms");
		return;
	}
	LogLine("[" + Stamp() + "] vpad unknown command '" + line + "'");
}

void Loop() {
	LogLine("[" + Stamp() + "] vpad started (cmd=" + CmdPath() + ")");
	FILETIME lastWrite = {};
	u64 lastAuto = 0;
	u32 applied = 0xFFFFFFFF;  // force the first Apply(0)
	while (g_running.load()) {
		u64 now = GetTickCount64();

		WIN32_FILE_ATTRIBUTE_DATA fad;
		if (GetFileAttributesExW(ConvertUTF8ToWString(CmdPath()).c_str(), GetFileExInfoStandard, &fad)) {
			if (CompareFileTime(&fad.ftLastWriteTime, &lastWrite) != 0) {
				lastWrite = fad.ftLastWriteTime;
				std::string all = ReadAll(CmdPath());
				// use the last non-empty line
				std::string last;
				size_t pos = 0;
				while (pos < all.size()) {
					size_t nl = all.find('\n', pos);
					std::string ln = all.substr(pos, (nl == std::string::npos ? all.size() : nl) - pos);
					pos = (nl == std::string::npos ? all.size() : nl + 1);
					// trim
					size_t a = ln.find_first_not_of(" \t\r\n");
					if (a == std::string::npos) continue;
					size_t b = ln.find_last_not_of(" \t\r\n");
					last = ln.substr(a, b - a + 1);
				}
				if (!last.empty()) HandleCommand(last);
			}
		}

		// release an expired manual press
		if (g_bits.load() != 0 && now >= g_holdUntil.load()) {
			g_bits = 0;
		}

		// auto cadence: press for kHoldDefaultMs every interval
		int interval = g_autoInterval.load();
		u32 autoBit = g_autoBits.load();
		if (autoBit && interval > 0 && now - lastAuto >= (u64)interval) {
			lastAuto = now;
			g_bits = autoBit;
			g_holdUntil = now + (u64)kHoldDefaultMs;
		}

		u32 mask = g_bits.load();
		if (mask != applied) {
			Apply(mask);
			applied = mask;
		}
		Sleep(kTickMs);
	}
	Apply(0);
	LogLine("[" + Stamp() + "] vpad stopped");
}

}  // namespace

u32 BitFromName(const char *name) {
	if (!name || !name[0]) return 0;
	struct Pair { const char *n; u32 b; };
	static const Pair kMap[] = {
		{ "cross", CTRL_CROSS }, { "circle", CTRL_CIRCLE },
		{ "square", CTRL_SQUARE }, { "triangle", CTRL_TRIANGLE },
		{ "start", CTRL_START }, { "select", CTRL_SELECT },
		{ "up", CTRL_UP }, { "down", CTRL_DOWN },
		{ "left", CTRL_LEFT }, { "right", CTRL_RIGHT },
		{ "l", CTRL_LTRIGGER }, { "r", CTRL_RTRIGGER },
		{ "hold", CTRL_HOLD },
	};
	for (const Pair &p : kMap)
		if (!_stricmp(name, p.n)) return p.b;
	return 0;
}

void Press(u32 bits, int holdMs) {
	if (holdMs <= 0) holdMs = kHoldDefaultMs;
	g_bits = bits & CTRL_MASK_USER;
	g_holdUntil = GetTickCount64() + (u64)holdMs;
}

void SetAuto(u32 bits, int intervalMs) {
	g_autoBits = bits & CTRL_MASK_USER;
	g_autoInterval = intervalMs > 0 ? intervalMs : 0;
}

void Clear() {
	g_bits = 0;
	g_autoBits = 0;
	g_autoInterval = 0;
	Apply(0);
}

void Start() {
	if (g_running.exchange(true)) return;
	g_thread = std::thread(Loop);
}

void Stop() {
	g_running.store(false);
	bool jb = g_thread.joinable();
	LogLine(std::string("[stop] joinable_before=") + (jb ? "1" : "0"));
	if (jb) g_thread.join();
	LogLine(std::string("[stop] joinable_after=") + (g_thread.joinable() ? "1" : "0"));
}

}  // namespace VirtualPad