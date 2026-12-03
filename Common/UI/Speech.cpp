#include "Common/UI/Speech.h"
#include "Common/UI/SpeechEngine/EnginePaths.h"

#include "Common/Log.h"
#include "Common/Data/Encoding/Utf8.h"
#include "Common/TimeUtil.h"
#include "Common/UI/View.h"
#include "Core/Config.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32) && !defined(__MINGW32__)
#include <windows.h>
#include <sapi.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "sapi.lib")
#endif

namespace UI {

#if defined(_WIN32) && !defined(__MINGW32__)
const std::vector<SpeechVoiceInfo> &EnumSpeechVoices();
#endif

// Data folder shared with the external OCR reader (env PSPOCRDIR). Keeps the
// speech trace and voice dumps next to the emulator, so a copied folder works
// on any drive. Without the variable it falls back to the executable folder.
// Windows: go through the wide environment, because getenv() returns the ANSI
// form and mangles non-ASCII folder names like "C:\便携测试".
static std::string SpeechDataPath(const char *name) {
	const char *dir = getenv("PSPOCRDIR");
	if (dir && *dir) {
		std::string s(dir);
		if (s.back() != '\\' && s.back() != '/')
			s.push_back('\\');
		s += name;
		return s;
	}
	return SpeechEngine::DataPath(name);
}

static FILE *SpeechOpen(const char *name, const char *mode) {
#if defined(_WIN32) && !defined(__MINGW32__)
	const wchar_t *dir = _wgetenv(L"PSPOCRDIR");
	std::wstring w;
	if (dir && *dir) {
		w.assign(dir);
		if (w.back() != L'\\' && w.back() != L'/')
			w.push_back(L'\\');
		w += ConvertUTF8ToWString(name);
	} else {
		// No PSPOCRDIR: keep files next to the executable, never on a fixed drive.
		w = ConvertUTF8ToWString(SpeechEngine::DataPath(name));
	}
	std::wstring wmode;
	for (const char *p = mode; p && *p; p++)
		wmode.push_back((wchar_t)*p);
	return _wfopen(w.c_str(), wmode.c_str());
#else
	std::string p = SpeechDataPath(name);
	return fopen(p.c_str(), mode);
#endif
}


namespace {

std::function<void(const std::string &, SpeechPriority)> g_speechCallback;
bool g_speechEnabled = true;
bool g_backendInstalled = false;

std::string g_lastSpoken;
double g_lastSpokenTime = 0.0;

// Desired settings, written from the UI thread and read by the speech worker.
std::mutex g_settingsMutex;
std::string g_desiredVoiceId;
int g_desiredVoiceVersion = 0;
// Default: about 70% of the voice's own pace, which lands near 5 Chinese
// characters per second - the fast default read whole lines in one breath.
int g_ratePercent = 70;
int g_volumePercent = 100;

std::function<void(bool)> g_activityCallback;

// Voice enumeration is slow, so the result is cached.
std::vector<SpeechVoiceInfo> g_voices;

bool g_voicesEnumerated = false;

}  // namespace

#if defined(_WIN32) && !defined(__MINGW32__)

namespace {

std::mutex g_queueMutex;
std::condition_variable g_queueCv;
std::deque<std::pair<std::string, bool>> g_queue;  // text, purge-before-speak
bool g_workerStarted = false;
bool g_workerQuit = false;

std::wstring Utf8ToWide(const std::string &utf8) {
	if (utf8.empty())
		return std::wstring();
	int len = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), nullptr, 0);
	if (len <= 0)
		return std::wstring();
	std::wstring out;
	out.resize(len);
	MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), (int)utf8.size(), &out[0], len);
	return out;
}

std::wstring EscapeXml(const std::wstring &in) {
	std::wstring out;
	out.reserve(in.size() + 8);
	for (wchar_t c : in) {
		switch (c) {
		case L'&': out += L"&amp;"; break;
		case L'<': out += L"&lt;"; break;
		case L'>': out += L"&gt;"; break;
		case L'"': out += L"&quot;"; break;
		case L'\'': out += L"&apos;"; break;
		default: out += c; break;
		}
	}
	return out;
}

// A true percentage speed needs SSML: ISpVoice::SetRate only offers -10..+10.
// ISpVoice::SetRate is the knob these offline natural voices actually honour:
// prosody rate is quantised for them (100% and 90% render the exact same audio),
// while SetRate moves a short line from 1.57 s to 4.7 s. Keep 5 percent per step,
// so the accessibility slider still reads as a percentage.
int SpRateForPercent(int percent) {
	int step = (percent - 100) / 5;
	if (step < -10) step = -10;
	if (step > 10) step = 10;
	return step;
}

std::wstring BuildSsml(const std::wstring &text, int ratePercent) {
	// Speed is applied with SetRate instead (see SpRateForPercent); keep prosody
	// neutral here so the two knobs do not stack.
	(void)ratePercent;
	wchar_t rate[32];
	swprintf(rate, 32, L"%d%%", 100);
	std::wstring out = L"<speak version=\"1.0\" xmlns=\"http://www.w3.org/2001/10/synthesis\" xml:lang=\"zh-CN\"><prosody rate=\"";
	out += rate;
	out += L"\">";
	out += EscapeXml(text);
	out += L"</prosody></speak>";
	return out;
}

void NotifyActivity(bool speaking) {
	if (g_activityCallback)
		g_activityCallback(speaking);
}

bool HasPendingUtterance() {
	std::lock_guard<std::mutex> lock(g_queueMutex);
	return !g_queue.empty();
}

// Runs on the speech worker only. Returns as soon as something newer is queued,
// so a focus change during a long sentence is not stuck behind that sentence.
// GetStatus()->dwRunningState never reaches idle with the offline natural voices
// (it sits in "speaking" long after the audio ended, which cost a full 20 s per
// line), while WaitUntilDone reports the real end of the stream, so use that.
// The offline natural voices stop answering WaitUntilDone once SetRate has been
// used on the voice, so the wait also stops at an estimate of the audio length.
// 11.6 characters per second at the neutral rate; the factors follow SetRate.
static unsigned EstimateSpeechMs(const std::wstring &text, int step) {
	int chars = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] != L' ')
			chars++;
	}
	static const double kFactor[] = { 1.00, 1.22, 1.40, 1.57, 1.84, 2.21, 2.35, 2.54, 2.75, 2.99, 3.20 };
	int idx = step < 0 ? -step : 0;
	if (idx > 10)
		idx = 10;
	unsigned ms = (unsigned)(chars * (1000.0 / 11.6) * kFactor[idx]);
	if (ms < 300)
		ms = 300;
	return ms;
}

void WaitWhileSpeaking(ISpVoice *voice, unsigned estMs) {
	DWORD start = GetTickCount();
	for (int i = 0; i < 400; i++) {
		if (HasPendingUtterance())
			return;
		if (voice->WaitUntilDone(50) == S_OK)
			break;
		if (GetTickCount() - start >= estMs)
			break;
	}
	// Keep the game ducked a moment past the last syllable, but wake up at once
	// if the user has already moved on.
	for (int i = 0; i < 6; i++) {
		if (HasPendingUtterance())
			return;
		Sleep(50);
	}
	NotifyActivity(false);
}

// Higher is better. Windows natural / neural voices win over the legacy SAPI5
// ones because they sound far better for long prose; Chinese beats anything else.
// Returns the token name, or its id when the name attribute is missing.
static std::wstring VoiceTokenLabel(ISpObjectToken *token) {
	WCHAR *name = nullptr;
	std::wstring out;
	if (SUCCEEDED(token->GetStringValue(L"Name", &name)) && name) {
		out = name;
		CoTaskMemFree(name);
	}
	WCHAR *id = nullptr;
	if (SUCCEEDED(token->GetId(&id)) && id) {
		if (out.empty())
			out = id;
		else
			out += L" | ";
		if (!out.empty() && out.back() == L'|')
			out += id;
		CoTaskMemFree(id);
	}
	return out;
}

static int ScoreVoiceToken(ISpObjectToken *token) {
	int score = 0;
	const std::wstring n = VoiceTokenLabel(token);
	// Edge cloud voices enumerate and SetVoice without error, but Speak answers
	// "Invalid HTTP status". Their names carry "Online" (or the id starts with
	// Edge-), while the offline natural voices live under the same enumerator
	// with a "Local-..." id and no "Online" in the name, so exclude only those.
	if (n.find(L"Online") != std::wstring::npos || n.find(L"Edge-") != std::wstring::npos)
		return -1000;
	if (n.find(L"Natural") != std::wstring::npos || n.find(L"Neural") != std::wstring::npos)
		score += 100;
	if (n.find(L"Xiaoxiao") != std::wstring::npos || n.find(L"Yunxi") != std::wstring::npos ||
		n.find(L"Yunyang") != std::wstring::npos)
		score += 20;
	if (n.find(L"804") != std::wstring::npos || n.find(L"zh-CN") != std::wstring::npos ||
		n.find(L"HUIHUI") != std::wstring::npos || n.find(L"Huihui") != std::wstring::npos ||
		n.find(L"Kangkang") != std::wstring::npos || n.find(L"Yaoyao") != std::wstring::npos)
		score += 10;
	return score;
}

// Collects every voice of one category, Chinese first, with its score.
static void CollectVoiceTokens(ISpObjectTokenCategory *cat, const wchar_t *categoryId,
	std::vector<std::pair<int, ISpObjectToken *>> &out) {
	if (!cat || FAILED(cat->SetId(categoryId, FALSE)))
		return;
	IEnumSpObjectTokens *tokens = nullptr;
	if (FAILED(cat->EnumTokens(L"Language=804", nullptr, &tokens)) || !tokens) {
		if (FAILED(cat->EnumTokens(nullptr, nullptr, &tokens)) || !tokens)
			return;
	}
	ULONG count = 0;
	tokens->GetCount(&count);
	for (ULONG i = 0; i < count; i++) {
		ISpObjectToken *tok = nullptr;
		if (FAILED(tokens->Item(i, &tok)) || !tok)
			continue;
		out.push_back(std::make_pair(ScoreVoiceToken(tok), tok));
	}
	tokens->Release();
}

// Owns the SAPI voice and does the blocking work, so the UI thread never waits.
void SpeechWorkerProc() {
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	ISpVoice *voice = nullptr;
	HRESULT hr = CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, (void **)&voice);
	int appliedVoiceVersion = -1;
	int appliedRate = -100;
	std::string chosenVoiceName;
	if (SUCCEEDED(hr) && voice) {
		// Prefer a Chinese voice (LCID 0x804). If there is none, the system default stays.
		ISpObjectTokenCategory *cat = nullptr;
		if (SUCCEEDED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory, (void **)&cat)) && cat) {
			std::vector<std::pair<int, ISpObjectToken *>> cands;
			CollectVoiceTokens(cat, SPCAT_VOICES, cands);
			CollectVoiceTokens(cat, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices", cands);
			std::stable_sort(cands.begin(), cands.end(),
				[](const std::pair<int, ISpObjectToken *> &a, const std::pair<int, ISpObjectToken *> &b) { return a.first > b.first; });
			for (size_t i = 0; i < cands.size(); i++) {
				ISpObjectToken *tok = cands[i].second;
				if (SUCCEEDED(voice->SetVoice(tok))) {
					const std::wstring label = VoiceTokenLabel(tok);
					char nb[1024] = { 0 };
					if (!label.empty() && WideCharToMultiByte(CP_UTF8, 0, label.c_str(), -1, nb, 1023, nullptr, nullptr) > 0)
						chosenVoiceName = nb;
					break;
				}
				tok->Release();
				cands[i].second = nullptr;
			}
			for (size_t i = 0; i < cands.size(); i++) {
				if (cands[i].second)
					cands[i].second->Release();
			}
			cat->Release();
		}
		voice->SetRate(0);
		voice->SetVolume(100);
		INFO_LOG(Log::UI, "Speech: SAPI voice ready");
		if (getenv("PSPSPEAKLOG")) {
			const std::vector<SpeechVoiceInfo> &vs = EnumSpeechVoices();
			FILE *vf = SpeechOpen("speech_voices.log", "w");
			if (vf) {
				for (size_t i = 0; i < vs.size(); i++)
					fprintf(vf, "%d\t%s\t%s\n", (int)i, vs[i].label.c_str(), vs[i].id.c_str());
				fclose(vf);
			}
			FILE *af = SpeechOpen("speech_voices.log", "a");
			if (af) {
				fprintf(af, "applied\t%s\n", chosenVoiceName.empty() ? "(system default)" : chosenVoiceName.c_str());
				fclose(af);
			}
			INFO_LOG(Log::UI, "Speech: applied voice %s", chosenVoiceName.c_str());
		}
		// Boot straight into a game never builds the main menu, so the saved
		// voice has to be applied here as well, not only from the settings screen.
		if (!g_Config.sSpeechVoiceUI.empty()) {
			SetSpeechVoice(g_Config.sSpeechVoiceUI);
		}
		// One startup line so a blind tester knows the audio path works before
		// focus navigation is exercised. Silent users can turn speech off later.
		{
			int startupRate = 100;
			{
				std::lock_guard<std::mutex> lock(g_settingsMutex);
				startupRate = g_ratePercent;
			}
			voice->SetRate(SpRateForPercent(startupRate));
		}
		voice->Speak(L"<speak version=\"1.0\" xmlns=\"http://www.w3.org/2001/10/synthesis\" xml:lang=\"zh-CN\">语音就绪。用方向键移动，会读出当前项目。</speak>", SPF_ASYNC | SPF_IS_XML | SPF_PURGEBEFORESPEAK, nullptr);
	} else {
		ERROR_LOG(Log::UI, "Speech: SAPI voice creation failed (0x%08x)", (unsigned)hr);
	}

	while (true) {
		std::pair<std::string, bool> item;
		{
			std::unique_lock<std::mutex> lock(g_queueMutex);
			g_queueCv.wait(lock, [] { return !g_queue.empty() || g_workerQuit; });
			if (g_queue.empty() && g_workerQuit)
				break;
			item = g_queue.front();
			g_queue.pop_front();
		}
		if (!voice)
			continue;
		if (item.first.empty()) {
			// Empty text + purge = stop right now.
			voice->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
			NotifyActivity(false);
			continue;
		}

		// Pick up settings changed on the accessibility page.
		std::string wantedVoice;
		int wantedVersion = 0;
		int ratePercent = 100;
		int volumePercent = 100;
		{
			std::lock_guard<std::mutex> lock(g_settingsMutex);
			wantedVoice = g_desiredVoiceId;
			wantedVersion = g_desiredVoiceVersion;
			ratePercent = g_ratePercent;
			volumePercent = g_volumePercent;
		}
		if (wantedVersion != appliedVoiceVersion) {
			bool applyFailed = false;
			if (!wantedVoice.empty()) {
				// SAPI accepts a token id that does not exist without complaining,
				// so ask the enumerator whether this voice is really installed.
				const std::vector<SpeechVoiceInfo> &known = EnumSpeechVoices();
				bool installed = known.empty();
				for (size_t i = 0; i < known.size(); i++) {
					if (known[i].id == wantedVoice) {
						// Cloud/Online voices enumerate and even accept SetVoice, but
						// their Speak call never produces real audio, so treat them as
						// unsupported when a saved setting points at one.
						installed = known[i].id.find("Edge-") == std::string::npos &&
							known[i].id.find("Online") == std::string::npos;
						break;
					}
				}
				if (!installed) {
					applyFailed = true;
				} else {
					ISpObjectToken *token = nullptr;
					if (SUCCEEDED(CoCreateInstance(CLSID_SpObjectToken, nullptr, CLSCTX_ALL, IID_ISpObjectToken, (void **)&token)) && token) {
						std::wstring id = Utf8ToWide(wantedVoice);
						bool ok = SUCCEEDED(token->SetId(SPCAT_VOICES, id.c_str(), FALSE));
						if (!ok)
							ok = SUCCEEDED(token->SetId(L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices", id.c_str(), FALSE));
						if (ok)
							ok = SUCCEEDED(voice->SetVoice(token));
						token->Release();
						applyFailed = !ok;
					} else {
						applyFailed = true;
					}
				}
			}
			{
				FILE *vf = SpeechOpen("speech_trace.log", "a");
				if (vf) {
					fprintf(vf, "[voice] apply '%s' -> %s\n", wantedVoice.empty() ? "(system default)" : wantedVoice.c_str(),
						applyFailed ? "failed, keeping the voice picked at startup" : "ok");
					fclose(vf);
				}
			}
			if (applyFailed) {
				// Saved voice does not exist on this machine (another PC, or the
				// voice pack was removed). Drop the request and keep the system
				// default voice instead of going silent.
				{
					std::lock_guard<std::mutex> lock(g_settingsMutex);
					g_desiredVoiceId.clear();
					g_desiredVoiceVersion++;
				}
			}
			appliedVoiceVersion = wantedVersion;
		}
		voice->SetVolume((USHORT)std::clamp(volumePercent, 0, 100));
		const int wantRate = SpRateForPercent(ratePercent);
		if (wantRate != appliedRate) {
			voice->SetRate(wantRate);
			appliedRate = wantRate;
		}

		const std::wstring spoken = Utf8ToWide(item.first);
		std::wstring wide = BuildSsml(spoken, ratePercent);
		DWORD flags = SPF_ASYNC | SPF_IS_XML;
		if (item.second)
			flags |= SPF_PURGEBEFORESPEAK;
		DWORD speakStart = GetTickCount();
		HRESULT speakHr = voice->Speak(wide.c_str(), flags, nullptr);
		WaitWhileSpeaking(voice, (unsigned)(EstimateSpeechMs(spoken, wantRate) * 1.25) + 200);
		DWORD speakMs = GetTickCount() - speakStart;
		// Keep the outcome visible: a cloud voice answers "Invalid HTTP status"
		// here and would otherwise go silent with no trace at all.
		FILE *tf = SpeechOpen("speech_trace.log", "a");
		if (tf) {
			fprintf(tf, "[speak] hr=0x%08x ms=%u\n", (unsigned)speakHr, (unsigned)speakMs);
			fclose(tf);
		}
	}

	if (voice)
		voice->Release();
	CoUninitialize();
}

void PushUtterance(const std::string &text, SpeechPriority priority) {
	{
		std::lock_guard<std::mutex> lock(g_queueMutex);
		if (priority == SpeechPriority::INTERRUPT) {
			g_queue.clear();
			g_queue.emplace_back(text, true);
		} else {
			if (g_queue.size() >= 6)
				g_queue.pop_front();
			g_queue.emplace_back(text, false);
		}
		if (!g_workerStarted) {
			g_workerStarted = true;
			std::thread(SpeechWorkerProc).detach();
		}
	}
	// Duck the game right away instead of waiting for the worker to wake up.
	if (!text.empty())
		NotifyActivity(true);
	g_queueCv.notify_one();
}

}  // namespace

#endif

void SetSpeechCallback(std::function<void(const std::string &, SpeechPriority)> callback) {
	g_speechCallback = std::move(callback);
}

bool IsSpeechEnabled() {
	return g_speechEnabled;
}

void SetSpeechEnabled(bool enabled) {
	if (g_speechEnabled == enabled)
		return;
	g_speechEnabled = enabled;
	// Let any already queued confirmation finish instead of cutting it off:
	// turning speech off must still be audible, or the screen goes silent mid-toggle.
}

void EnsureSpeechBackend() {
	if (g_backendInstalled)
		return;
	g_backendInstalled = true;
#if defined(_WIN32) && !defined(__MINGW32__)
	SetSpeechCallback([](const std::string &text, SpeechPriority priority) {
		PushUtterance(text, priority);
	});
	INFO_LOG(Log::UI, "Speech: backend = Windows SAPI");
#else
	INFO_LOG(Log::UI, "Speech: platform backend not implemented yet");
#endif
}

void SetSpeechActivityCallback(std::function<void(bool)> callback) {
	g_activityCallback = std::move(callback);
}

void SetSpeechVoice(const std::string &voiceId) {
	{
		std::lock_guard<std::mutex> lock(g_settingsMutex);
		if (g_desiredVoiceId == voiceId)
			return;
		g_desiredVoiceId = voiceId;
		g_desiredVoiceVersion++;
	}
	EnsureSpeechBackend();
}

void SetSpeechRatePercent(int percent) {
	const int clamped = std::clamp(percent, 30, 200);
	std::lock_guard<std::mutex> lock(g_settingsMutex);
	g_ratePercent = clamped;
}

void SetSpeechVolumePercent(int percent) {
	const int clamped = std::clamp(percent, 0, 100);
	std::lock_guard<std::mutex> lock(g_settingsMutex);
	g_volumePercent = clamped;
}

#if defined(_WIN32) && !defined(__MINGW32__)
// Enumerates voices of one token category (classic SAPI or the OneCore store
// where Windows "natural" voices live) and appends them to g_voices.
static void EnumCategoryVoices(ISpObjectTokenCategory *cat, const wchar_t *categoryId) {
	if (!cat || FAILED(cat->SetId(categoryId, FALSE)))
		return;
	IEnumSpObjectTokens *tokens = nullptr;
	if (FAILED(cat->EnumTokens(L"Language=804", nullptr, &tokens)) || !tokens)
		cat->EnumTokens(nullptr, nullptr, &tokens);
	if (!tokens)
		return;
	ULONG count = 0;
	tokens->GetCount(&count);
	for (ULONG i = 0; i < count; i++) {
		ISpObjectToken *token = nullptr;
		if (FAILED(tokens->Item(i, &token)) || !token)
			continue;
		SpeechVoiceInfo info;
		WCHAR *id = nullptr;
		if (SUCCEEDED(token->GetId(&id)) && id) {
			const int len = WideCharToMultiByte(CP_UTF8, 0, id, -1, nullptr, 0, nullptr, nullptr);
			if (len > 0) {
				info.id.resize(len - 1);
				WideCharToMultiByte(CP_UTF8, 0, id, -1, &info.id[0], len, nullptr, nullptr);
			}
			CoTaskMemFree(id);
		}
		WCHAR *name = nullptr;
		if (SUCCEEDED(token->GetStringValue(L"Name", &name)) && name) {
			const int len = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
			if (len > 0) {
				info.label.resize(len - 1);
				WideCharToMultiByte(CP_UTF8, 0, name, -1, &info.label[0], len, nullptr, nullptr);
			}
			CoTaskMemFree(name);
		}
		WCHAR *gender = nullptr;
		if (SUCCEEDED(token->GetStringValue(L"Gender", &gender)) && gender) {
			if (wcscmp(gender, L"Male") == 0)
				info.label += "（男）";
			else if (wcscmp(gender, L"Female") == 0)
				info.label += "（女）";
			CoTaskMemFree(gender);
		}
		if (info.label.empty())
			info.label = info.id;
		bool dup = false;
		for (size_t k = 0; k < g_voices.size(); k++) {
			if (g_voices[k].id == info.id) {
				dup = true;
				break;
			}
		}
		if (!info.id.empty() && !dup)
			g_voices.push_back(info);
		token->Release();
	}
	tokens->Release();
}
#endif

const std::vector<SpeechVoiceInfo> &EnumSpeechVoices() {
#if defined(_WIN32) && !defined(__MINGW32__)
	if (g_voicesEnumerated)
		return g_voices;
	g_voicesEnumerated = true;

	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	ISpObjectTokenCategory *cat = nullptr;
	if (SUCCEEDED(CoCreateInstance(CLSID_SpObjectTokenCategory, nullptr, CLSCTX_ALL, IID_ISpObjectTokenCategory, (void **)&cat)) && cat) {
		EnumCategoryVoices(cat, SPCAT_VOICES);
		EnumCategoryVoices(cat, L"HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech_OneCore\\Voices");
		cat->Release();
	}

	if (getenv("PSPSPEAKLOG")) {
		FILE *f = SpeechOpen("speech_voices.log", "w");
		if (f) {
			for (size_t i = 0; i < g_voices.size(); i++)
				fprintf(f, "%d\t%s\t%s\n", (int)i, g_voices[i].label.c_str(), g_voices[i].id.c_str());
			fclose(f);
		}
	}
#endif
	return g_voices;
}

void SpeechTrace(const std::string &text);

void Speak(const std::string &textUtf8, SpeechPriority priority) {
	if (!g_speechEnabled || textUtf8.empty())
		return;
	EnsureSpeechBackend();
	if (!g_speechCallback)
		return;

	// Repeating the same line within 150ms is noise, not information.
	const double now = time_now_d();
	if (priority != SpeechPriority::INTERRUPT && textUtf8 == g_lastSpoken && now - g_lastSpokenTime < 0.15)
		return;
	g_lastSpoken = textUtf8;
	g_lastSpokenTime = now;

	SpeechTrace(textUtf8);
	g_speechCallback(textUtf8, priority);
}

void StopSpeech() {
	if (g_speechCallback)
		g_speechCallback(std::string(), SpeechPriority::INTERRUPT);
	if (g_activityCallback)
		g_activityCallback(false);
}

// Debug aid for verifying the speech layer without audio: set PPSSPP_SPEECH_LOG
// to a file path and every spoken line gets appended there. No-op when unset.
void SpeechTrace(const std::string &text) {
	if (text.empty())
		return;
#if defined(_WIN32) && !defined(__MINGW32__)
	// Wide path: the env value may contain non-ASCII folder names.
	FILE *f = nullptr;
	const wchar_t *wpath = _wgetenv(L"PPSSPP_SPEECH_LOG");
	if (wpath && *wpath)
		f = _wfopen(wpath, L"a");
	else
		f = SpeechOpen("speech_trace.log", "a");
	if (f) {
		fwrite(text.c_str(), 1, text.size(), f);
		fputc('\n', f);
		fclose(f);
	}
#else
	const char *path = getenv("PPSSPP_SPEECH_LOG");
	std::string fallback;
	if (!path || !*path) {
		fallback = SpeechDataPath("speech_trace.log");
		path = fallback.c_str();
	}
	std::ofstream out(path, std::ios::app);
	if (out)
		out << text << "\n";
#endif
}

std::string SpokenTextForView(const View *view) {
	if (!view)
		return std::string();
	return view->SpokenText();
}

}  // namespace UI
