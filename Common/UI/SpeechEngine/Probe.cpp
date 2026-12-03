// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/Probe.h"
#include "Common/UI/SpeechEngine/Backend.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"

#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Common/Log.h"
#include "Common/Data/Encoding/Utf8.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <vector>

// Environment variables on Windows are wide; getenv() hands back ANSI bytes,
// which would land in the JSON as mojibake for a Chinese game title.
// Only ASCII variable names are used here, so the widening below is trivial.
#ifdef _WIN32
static std::string EnvUtf8(const char *asciiName) {
	std::wstring name(asciiName, asciiName + strlen(asciiName));
	const wchar_t *v = _wgetenv(name.c_str());
	return v ? ConvertWStringToUTF8(v) : std::string();
}
#else
static std::string EnvUtf8(const char *asciiName) {
	const char *v = getenv(asciiName);
	return v ? std::string(v) : std::string();
}
#endif

namespace SpeechEngine {

namespace {

// Long enough that the first dialogue page of a fresh boot is on screen even
// on a slow machine, short enough that a tester does not wait long for the
// verdict. The probe costs nothing while it waits.
const int kWindowMs = 12000;

u64 NowMs() {
	using namespace std::chrono;
	static const auto t0 = steady_clock::now();
	return (u64)duration_cast<milliseconds>(steady_clock::now() - t0).count();
}

struct ExtraChannel {
	std::string id;
	ProbeChannelFn fn;
};

std::mutex g_lock;
std::vector<ExtraChannel> g_extra;
std::vector<Backend *> g_backends;
bool g_armed = false;
bool g_evaluated = false;
u64 g_startMs = 0;

std::string JsonEsc(const std::string &in) {
	std::string out;
	out.reserve(in.size() + 8);
	for (size_t i = 0; i < in.size(); i++) {
		char c = in[i];
		switch (c) {
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if ((unsigned char)c < 0x20) {
				char b[8];
				snprintf(b, sizeof(b), "\\u%04x", (unsigned char)c);
				out += b;
			} else {
				out += c;
			}
			break;
		}
	}
	return out;
}

std::string Stamp() {
	time_t now = time(nullptr);
	tm t;
#if defined(_WIN32)
	localtime_s(&t, &now);
#else
	localtime_r(&now, &t);
#endif
	char b[32];
	strftime(b, sizeof(b), "%Y-%m-%dT%H:%M:%S", &t);
	return std::string(b);
}

// Tie-break order when two channels report the same score: the cheaper and
// better understood channel wins. Feed is the reader's own pipeline; the
// codepoint hook is exact; memory text still needs pointer proof; texture
// tiles need the whole tile decoder before they are worth anything.
int ChannelRank(const std::string &id) {
	if (id == "feed") return 0;
	if (id == "codepoint") return 1;
	if (id == "mem") return 2;
	if (id == "tex") return 3;
	if (id == "ocr") return 4;
	return 9;
}

bool BuildResults(const std::vector<Backend *> &backends, std::vector<ProbeChannelResult> &out) {
	for (size_t i = 0; i < backends.size(); i++) {
		Backend *b = backends[i];
		if (!b)
			continue;
		ProbeResult pr = b->Probe(500);
		ProbeChannelResult r;
		r.id = b->Name();
		r.hit = pr.hit;
		r.score = pr.score;
		r.evidence = pr.evidence;
		out.push_back(r);
	}
	for (size_t i = 0; i < g_extra.size(); i++) {
		ProbeChannelResult r;
		if (g_extra[i].fn)
			r = g_extra[i].fn();
		if (r.id.empty())
			r.id = g_extra[i].id;
		out.push_back(r);
	}
	return !out.empty();
}

void WriteFile(const std::string &name, const std::string &text, const char *mode) {
	FILE *f = File::OpenCFile(Path(DebugPath(name.c_str())), mode);
	if (!f) {
		WARN_LOG(Log::Common, "Probe: cannot write %s", name.c_str());
		return;
	}
	fputs(text.c_str(), f);
	fclose(f);
}

void Evaluate() {
	std::vector<ProbeChannelResult> results;
	BuildResults(g_backends, results);

	std::vector<ProbeChannelResult> hits;
	for (size_t i = 0; i < results.size(); i++) {
		if (results[i].hit)
			hits.push_back(results[i]);
	}
	std::stable_sort(hits.begin(), hits.end(), [](const ProbeChannelResult &a, const ProbeChannelResult &b) {
		if (a.score != b.score)
			return a.score > b.score;
		return ChannelRank(a.id) < ChannelRank(b.id);
	});

	// An operator override always wins, and is recorded as such, so a bad
	// automatic verdict can be compared against a good manual one.
	std::vector<std::string> forced;
	if (const char *env = getenv("PSPPROBE_FORCE")) {
		std::string s(env);
		for (size_t i = 0; i < s.size(); i++)
			if (s[i] == ',') s[i] = '+';
		size_t start = 0;
		while (start <= s.size()) {
			size_t plus = s.find('+', start);
			std::string id = s.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
			if (!id.empty())
				forced.push_back(id);
			if (plus == std::string::npos)
				break;
			start = plus + 1;
		}
	}

	std::string primary = "none";
	std::string verify = "none";
	if (!forced.empty()) {
		primary = forced[0];
		if (forced.size() > 1)
			verify = forced[1];
	} else if (!hits.empty()) {
		primary = hits[0].id;
		if (hits.size() > 1)
			verify = hits[1].id;
	}

	const std::string game = EnvUtf8("PSPOCRGAME");

	std::string json;
	json += "{\n";
	json += "  \"version\": 1,\n";
	json += "  \"at\": \"" + JsonEsc(Stamp()) + "\",\n";
	json += "  \"game\": \"" + JsonEsc(game) + "\",\n";
	json += "  \"window_ms\": " + std::to_string(kWindowMs) + ",\n";
	json += "  \"channels\": [\n";
	for (size_t i = 0; i < results.size(); i++) {
		char score[32];
		snprintf(score, sizeof(score), "%.2f", results[i].score);
		json += "    {\"id\": \"" + JsonEsc(results[i].id) + "\", \"hit\": ";
		json += results[i].hit ? "true" : "false";
		json += ", \"score\": " + std::string(score);
		json += ", \"evidence\": \"" + JsonEsc(results[i].evidence) + "\"}";
		json += (i + 1 == results.size()) ? "\n" : ",\n";
	}
	json += "  ],\n";
	json += "  \"selection\": {\"primary\": \"" + JsonEsc(primary) + "\", \"verify\": \"" + JsonEsc(verify) + "\", \"forced\": ";
	json += forced.empty() ? "false" : "true";
	json += "}\n";
	json += "}\n";

	// One line per start, so five restarts can be diffed without reading the
	// pretty file five times.
	std::string hist;
	hist += "{\"at\": \"" + JsonEsc(Stamp()) + "\", \"game\": \"" + JsonEsc(game) + "\", \"primary\": \"" +
		JsonEsc(primary) + "\", \"verify\": \"" + JsonEsc(verify) + "\", \"forced\": ";
	hist += forced.empty() ? "false" : "true";
	hist += ", \"channels\": [";
	for (size_t i = 0; i < results.size(); i++) {
		hist += std::string(i ? ", " : "") + "{\"id\": \"" + JsonEsc(results[i].id) + "\", \"hit\": " +
			(results[i].hit ? "true" : "false") + "}";
	}
	hist += "]}\n";

	WriteFile("probe.json", json, "wb");
	WriteFile("probe_history.jsonl", hist, "ab");

	if (primary == "none")
		WARN_LOG(Log::Common, "Probe: no channel proved itself in %d ms", kWindowMs);
	else
		INFO_LOG(Log::Common, "Probe: primary=%s verify=%s forced=%d channels=%d", primary.c_str(), verify.c_str(),
			(int)(forced.empty() ? 0 : 1), (int)results.size());

	// One short line into the speech trace too: a blind tester cannot read
	// probe.json, and knowing which channel won is the first thing to report
	// when the reading goes wrong.
	FILE *tf = File::OpenCFile(Path(DebugPath("probe_trace.log")), "a");
	if (tf) {
		fprintf(tf, "probe primary=%s verify=%s game=%s\n", primary.c_str(), verify.c_str(), game.c_str());
		fclose(tf);
	}
}

}  // namespace

void RegisterProbeChannel(const std::string &id, ProbeChannelFn fn) {
	std::lock_guard<std::mutex> lock(g_lock);
	for (size_t i = 0; i < g_extra.size(); i++) {
		if (g_extra[i].id == id) {
			g_extra[i].fn = fn;
			return;
		}
	}
	ExtraChannel e;
	e.id = id;
	e.fn = fn;
	g_extra.push_back(e);
}

void StartSession(const std::vector<Backend *> &backends) {
	if (getenv("PSPPROBE") && std::string(getenv("PSPPROBE")) == "0") {
		INFO_LOG(Log::Common, "Probe disabled by PSPPROBE=0");
		return;
	}
	std::lock_guard<std::mutex> lock(g_lock);
	if (g_armed && !g_evaluated)
		return;
	g_backends = backends;
	g_armed = true;
	g_evaluated = false;
	g_startMs = NowMs();
	INFO_LOG(Log::Common, "Probe armed: window=%d ms backends=%d extras=%d", kWindowMs, (int)backends.size(),
		(int)g_extra.size());
}

void Tick() {
	{
		std::lock_guard<std::mutex> lock(g_lock);
		if (!g_armed || g_evaluated)
			return;
		if (NowMs() - g_startMs < (u64)kWindowMs)
			return;
		// Mark first so a slow evaluation can never run twice.
		g_evaluated = true;
	}
	Evaluate();
}

void ForgetSession() {
	std::lock_guard<std::mutex> lock(g_lock);
	g_armed = false;
	g_evaluated = false;
	g_backends.clear();
}

}  // namespace SpeechEngine