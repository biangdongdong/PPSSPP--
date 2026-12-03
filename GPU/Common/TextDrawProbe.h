// Copyright (c) 2026- PPSSPP Project.
// GPL 2.0 or later.

// Cross-platform probe: records which texture is drawn where each frame, so a
// text region on screen can be mapped back to the uploaded texture image.
// Works on any backend that goes through SoftwareTransform (GL, Vulkan, D3D,
// and therefore Windows, Android and macOS).

#pragma once

struct TransformedVertex;

namespace TextDrawProbe {
	// Off by default; enable from a debug switch or a probe command.
	void SetEnabled(bool on);
	bool Enabled();

	// Starts the OCR speech feed thread if PSPOCRFEED is set. Independent of
	// the texture-dump switch, so a reader can be attached to a stock boot.
	void EnsureOcrFeed();

	// Called after SoftwareTransform has produced final screen-space vertices.
	void OnDraw(int prim, const TransformedVertex *verts, int count, bool throughMode);

	// Where the log goes (memstick/PSP/drawprobe.log). Exposed for the UI.
	const char *LogPathForDisplay();

	// How many textures the decoder has dumped so far (probe evidence only).
	int DumpCount();
}
