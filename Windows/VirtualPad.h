// VirtualPad: injects gamepad state straight into the emulated PSP controller.
// No keyboard events, no OS-level input, no focus requirement: we write into the
// same structure that keyboard / real pads / touch all merge into, so a screen
// reader, an overlay window or another app cannot swallow these presses.
//
// Control channel (deliberately file based, so tests can drive it from any
// shell and so no hotkey has to fight with a screen reader):
//   E:\vpad.cmd  one of:
//     press <name> <holdMs>      e.g. "press cross 120"
//     auto  <name> <intervalMs>  e.g. "auto circle 2500"
//     stop
//   <name> is one of cross circle square triangle start select up down left
//   right l r hold.
#pragma once
#include "Common/CommonTypes.h"

namespace VirtualPad {
// Starts the watcher thread. Safe to call once at boot.
void Start();
void Stop();

// Direct API, for a UI layer that already has a key/menu action.
void Press(u32 bits, int holdMs);
void SetAuto(u32 bits, int intervalMs);
void Clear();

// Button name -> CTRL_* bit. Returns 0 for unknown names.
u32 BitFromName(const char *name);
}
