#pragma once

#include "UI/SimpleDialogScreen.h"

// Everything the speech layer can be tuned with, reachable with the D-pad only.
// Values are cycled in place: no pointer, no popups, and every change is spoken.
class AccessibilityScreen : public UISimpleBaseDialogScreen {
public:
	AccessibilityScreen();

	std::string_view GetTitle() const override { return "无障碍设置"; }

	const char *tag() const override { return "Accessibility"; }

protected:
	void CreateDialogViews(UI::ViewGroup *parent) override;
};
