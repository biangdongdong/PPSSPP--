#include "UI/SpeechSettings.h"

#include "Common/Log.h"
#include "Common/UI/Speech.h"
#include "Core/Config.h"

#include <algorithm>

namespace UI {

namespace {

bool g_duckCallbackInstalled = false;

void OnSpeechActivity(bool speaking) {
	if (!speaking || !g_Config.bSpeechDuck || !g_Config.bSpeechEnabled) {
		g_volumeDuckTarget = 1.0f;
		return;
	}
	g_volumeDuckTarget = std::clamp(g_Config.iSpeechDuckPercent, 25, 75) / 100.0f;
}

}  // namespace

void InitSpeechDucking() {
	if (g_duckCallbackInstalled)
		return;
	g_duckCallbackInstalled = true;
	SetSpeechActivityCallback(&OnSpeechActivity);
}

void ApplySpeechSettings() {
	EnsureSpeechBackend();
	InitSpeechDucking();

	SetSpeechEnabled(g_Config.bSpeechEnabled);
	SetSpeechRatePercent(g_Config.iSpeechRatePercent);
	SetSpeechVolumePercent(g_Config.iSpeechVolumePercent);
	// Only the UI voice is used until the text extraction layer lands.
	SetSpeechVoice(g_Config.sSpeechVoiceUI);

	// Nothing is talking right now, so never leave the game ducked.
	g_volumeDuckTarget = 1.0f;

	INFO_LOG(Log::UI, "Speech: settings applied (enabled=%d rate=%d volume=%d duck=%d/%d)", (int)g_Config.bSpeechEnabled,
		g_Config.iSpeechRatePercent, g_Config.iSpeechVolumePercent, (int)g_Config.bSpeechDuck, g_Config.iSpeechDuckPercent);
}

}  // namespace UI
