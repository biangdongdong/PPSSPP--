#pragma once

class PointerWrap;

void Register_sceFont();
void Register_sceLibFttt();

void __FontInit();
void __FontShutdown();
void __FontDoState(PointerWrap &p);

// Number of codepoints written to fontlog.log so far. Probe evidence only;
// stays 0 unless PSPFONTHLE is set.
int FontLogCodepointCount();