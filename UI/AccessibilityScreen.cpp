#include "UI/AccessibilityScreen.h"

#include "Common/UI/Speech.h"
#include "Common/UI/View.h"
#include "Common/UI/ViewGroup.h"
#include "Core/Config.h"
#include "UI/SpeechSettings.h"

#include <string>

namespace {

const char *VerbosityName(int value) {
	switch (value) {
	case 0: return "简洁";
	case 2: return "详细";
	default: return "标准";
	}
}

std::string RateLabel(int percent) {
	return "语速：" + std::to_string(percent) + "%";
}

std::string VolumeLabel(int percent) {
	return "音量：" + std::to_string(percent) + "%";
}

std::string DuckLabel(int percent) {
	return "压低到原音量的 " + std::to_string(percent) + "%";
}

// Wraps a value into [min, max] by step, so a cycler never gets stuck at the end.
int CycleValue(int value, int minValue, int maxValue, int step) {
	int next = value + step;
	if (next > maxValue)
		next = minValue;
	if (next < minValue)
		next = maxValue;
	return next;
}

// Feedback for a change: interrupt the previous line so the new value is heard now.
void SayNow(const std::string &text) {
	UI::Speak(text, UI::SpeechPriority::INTERRUPT);
}

}  // namespace

AccessibilityScreen::AccessibilityScreen()
	: UISimpleBaseDialogScreen(Path(), SimpleDialogFlags::ContentsCanScroll) {
}

void AccessibilityScreen::CreateDialogViews(UI::ViewGroup *parent) {
	using namespace UI;

	parent->Add(new ItemHeader("朗读"));
	parent->Add(new Spacer(6.0f));

	CheckBox *enable = parent->Add(new CheckBox(&g_Config.bSpeechEnabled, "朗读界面"));
	enable->OnClick.Add([](UI::EventParams &) {
		if (g_Config.bSpeechEnabled) {
			Speak("朗读已打开。方向键移动，确认键进入。", SpeechPriority::INTERRUPT);
		} else {
			// Keep this line audible even though the switch is now off: a blind user
			// must never be able to silence the page and then lose all feedback.
			Speak("朗读已关闭。本页标题和状态仍会照读。", SpeechPriority::INTERRUPT);
		}
		ApplySpeechSettings();
	});
	parent->Add(new Spacer(10.0f));

	// Interface verbosity.
	Choice *uiVerbosity = parent->Add(new Choice("界面详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityUI))));
	uiVerbosity->OnClick.Add([uiVerbosity](UI::EventParams &) {
		g_Config.iSpeechVerbosityUI = CycleValue(g_Config.iSpeechVerbosityUI, 0, 2, 1);
		uiVerbosity->SetText("界面详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityUI)));
		SayNow("界面详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityUI)));
	});

	// Story verbosity, kept separate from the interface one on purpose.
	Choice *gameVerbosity = parent->Add(new Choice("剧情详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityGame))));
	gameVerbosity->OnClick.Add([gameVerbosity](UI::EventParams &) {
		g_Config.iSpeechVerbosityGame = CycleValue(g_Config.iSpeechVerbosityGame, 0, 2, 1);
		gameVerbosity->SetText("剧情详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityGame)));
		SayNow("剧情详细度：" + std::string(VerbosityName(g_Config.iSpeechVerbosityGame)));
	});

	// Interface voice.
	const std::vector<SpeechVoiceInfo> &voices = EnumSpeechVoices();
	int voiceIndex = -1;
	for (size_t i = 0; i < voices.size(); i++) {
		if (voices[i].id == g_Config.sSpeechVoiceUI) {
			voiceIndex = (int)i;
			break;
		}
	}
	const std::string voiceText = voices.empty()
		? std::string("界面朗读音色：无可用音色")
		: std::string("界面朗读音色：") + (voiceIndex >= 0 ? voices[voiceIndex].label : "自动（" + voices[0].label + "）");
	Choice *voiceChoice = parent->Add(new Choice(voiceText));
	if (voices.empty()) {
		voiceChoice->SetEnabled(false);
	} else {
		Choice *choice = voiceChoice;
		choice->OnClick.Add([choice](UI::EventParams &) {
			const std::vector<SpeechVoiceInfo> &all = EnumSpeechVoices();
			int current = -1;
			for (size_t i = 0; i < all.size(); i++) {
				if (all[i].id == g_Config.sSpeechVoiceUI) {
					current = (int)i;
					break;
				}
			}
			const int next = (current + 1 >= (int)all.size()) ? 0 : current + 1;
			g_Config.sSpeechVoiceUI = all[next].id;
			choice->SetText("界面朗读音色：" + all[next].label);
			ApplySpeechSettings();
			SayNow("界面朗读音色：" + all[next].label);
		});
	}

	parent->Add(new Spacer(10.0f));
	parent->Add(new ItemHeader("语速与音量"));
	parent->Add(new Spacer(6.0f));

	Choice *rate = parent->Add(new Choice(RateLabel(g_Config.iSpeechRatePercent)));
	rate->OnClick.Add([rate](UI::EventParams &) {
		g_Config.iSpeechRatePercent = CycleValue(g_Config.iSpeechRatePercent, 30, 200, 5);
		rate->SetText(RateLabel(g_Config.iSpeechRatePercent));
		ApplySpeechSettings();
		SayNow(RateLabel(g_Config.iSpeechRatePercent));
	});

	Choice *volume = parent->Add(new Choice(VolumeLabel(g_Config.iSpeechVolumePercent)));
	volume->OnClick.Add([volume](UI::EventParams &) {
		g_Config.iSpeechVolumePercent = CycleValue(g_Config.iSpeechVolumePercent, 0, 100, 5);
		volume->SetText(VolumeLabel(g_Config.iSpeechVolumePercent));
		ApplySpeechSettings();
		SayNow(VolumeLabel(g_Config.iSpeechVolumePercent));
	});

	parent->Add(new Spacer(10.0f));
	parent->Add(new ItemHeader("提示"));
	parent->Add(new Spacer(6.0f));

	parent->Add(new CheckBox(&g_Config.bSpeechBeep, "操作提示音"));
	parent->Add(new CheckBox(&g_Config.bSpeechFirstTip, "首次进入自动讲解"));

	parent->Add(new Spacer(10.0f));
	parent->Add(new ItemHeader("游戏音量"));
	parent->Add(new Spacer(6.0f));

	CheckBox *duck = parent->Add(new CheckBox(&g_Config.bSpeechDuck, "朗读时压低游戏音量"));
	duck->OnClick.Add([](UI::EventParams &) {
		ApplySpeechSettings();
		SayNow(g_Config.bSpeechDuck ? "朗读时压低游戏音量，已打开" : "朗读时压低游戏音量，已关闭");
	});

	Choice *duckLevel = parent->Add(new Choice(DuckLabel(g_Config.iSpeechDuckPercent)));
	duckLevel->OnClick.Add([duckLevel](UI::EventParams &) {
		g_Config.iSpeechDuckPercent = CycleValue(g_Config.iSpeechDuckPercent, 25, 75, 25);
		duckLevel->SetText(DuckLabel(g_Config.iSpeechDuckPercent));
		ApplySpeechSettings();
		SayNow(DuckLabel(g_Config.iSpeechDuckPercent));
	});
	duckLevel->SetEnabledPtr(&g_Config.bSpeechDuck);
}
