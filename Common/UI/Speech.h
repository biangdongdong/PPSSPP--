#pragma once

#include <functional>
#include <string>
#include <vector>

namespace UI {

// Debug only: appends one line per spoken/traced string to PPSSPP_SPEECH_LOG.
void SpeechTrace(const std::string &text);

class View;

// One selectable system voice.
struct SpeechVoiceInfo {
	std::string id;     // opaque token id, store this in config
	std::string label;  // human readable, e.g. "慧慧（女）"
};

// How urgent a spoken line is.
// AMBIENT: background, may be dropped under pressure.
// NORMAL:  queued behind what is already speaking.
// INTERRUPT: cut off whatever is speaking right now.
enum class SpeechPriority {
	AMBIENT = 0,
	NORMAL = 1,
	INTERRUPT = 2,
};

// The backend is pluggable, same shape as SetSoundCallback in Root.h.
// Passing an empty text with INTERRUPT means "stop speaking".
void SetSpeechCallback(std::function<void(const std::string &, SpeechPriority)> callback);

void Speak(const std::string &textUtf8, SpeechPriority priority = SpeechPriority::NORMAL);
void StopSpeech();

// Global switch. Off = nothing is queued at all.
void SetSpeechEnabled(bool enabled);
bool IsSpeechEnabled();

// Installs the platform backend on first use. Safe to call repeatedly.
void EnsureSpeechBackend();

// Voices the current platform offers. Cached; empty when unsupported.
const std::vector<SpeechVoiceInfo> &EnumSpeechVoices();

// Voice selection by SpeechVoiceInfo::id. Empty = platform default (Chinese preferred).
void SetSpeechVoice(const std::string &voiceId);

// 30..200 percent, 100 = normal. Applied through SSML, so it is true percentage.
void SetSpeechRatePercent(int percent);

// 0..100 percent of system voice volume.
void SetSpeechVolumePercent(int percent);

// Notifies "speech is sounding" / "speech went quiet", used for ducking game audio.
void SetSpeechActivityCallback(std::function<void(bool speaking)> callback);

// Assembles one spoken sentence for the view under the cursor:
// name + current value + state. Empty means "this view says nothing".
std::string SpokenTextForView(const View *view);

}  // namespace UI


