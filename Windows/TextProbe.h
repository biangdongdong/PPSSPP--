#pragma once

namespace TextProbe {
// Starts the background text probe. It samples guest RAM every couple of
// seconds, extracts candidate dialogue strings (UTF-16 / GBK / Shift-JIS),
// checks whether something in RAM points at them, and appends new ones to
// E:\text_probe.log. Debug scaffolding: it never speaks and never touches UI.
void Start();
void Stop();

// Cheap counters for the Step 2 probe: how many scan passes ran, how many
// candidate strings were seen, and how many of them got pointer proof.
struct Stats {
	int scans = 0;
	int raw = 0;
	int texts = 0;
	int announced = 0;
};
Stats GetStats();
}
