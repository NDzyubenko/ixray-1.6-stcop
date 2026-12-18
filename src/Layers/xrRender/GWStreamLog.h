#pragma once
// [GW compat] logs resources that load while the level is being played (they cause hitches):
//   "~ [stream] model <name> 12.3 ms frame 4567"
#ifndef _EDITOR
#include "../../xrEngine/device.h"
#include "../../xrEngine/IGame_Level.h"

struct GWStreamTimer
{
	const char* kind; const char* name; CTimer t; bool on;
	GWStreamTimer(const char* k, const char* n) : kind(k), name(n)
	{
		on = g_pGameLevel != nullptr && !load_screen_renderer.IsActive();
		if (on) t.Start();
	}
	~GWStreamTimer()
	{
		if (!on) return;
		const float ms = t.GetElapsed_sec() * 1000.f;
		if (ms >= 2.f) Msg("~ [stream] %s %s %.1f ms frame %u", kind, name, ms, Device.dwFrame);
	}
};
#endif
