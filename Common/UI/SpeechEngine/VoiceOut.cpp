// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

#include "Common/UI/SpeechEngine/VoiceOut.h"
#include "Common/UI/Speech.h"

namespace SpeechEngine {

bool SpeakPage(const PageModel &page) {
	if (page.empty())
		return false;
	const std::string text = page.DialogText();
	if (text.empty())
		return false;
	// A page that replaced an older one cuts off what is still speaking, same
	// as the old leading-'@' feed marker.
	UI::Speak(text, page.interrupt ? UI::SpeechPriority::INTERRUPT : UI::SpeechPriority::NORMAL);
	return true;
}

}  // namespace SpeechEngine
