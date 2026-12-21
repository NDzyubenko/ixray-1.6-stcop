#pragma once
// [GW compat] Repeated asset warnings (missing bump maps, fixed THM chunks, streaming timings...) are harmless
// but flooded the log with hundreds of lines and buried real errors. Each category is printed a few times,
// then one line says the rest is hidden. Start the game with -gw_verbose to see all of them.
#include <atomic>

inline bool GWLogVerbose()
{
	static const bool verbose = strstr(Core.Params, "-gw_verbose") != nullptr;
	return verbose;
}

// Call as: static std::atomic<u32> s_cnt{0}; if (GWLogAllow(s_cnt, "bump maps", 5)) Msg(...);
inline bool GWLogAllow(std::atomic<u32>& counter, const char* category, u32 limit = 5)
{
	if (GWLogVerbose())
		return true;
	const u32 n = ++counter;
	if (n <= limit)
		return true;
	if (n == limit + 1)
		Msg("~ [GW compat] more '%s' messages are hidden (start with -gw_verbose to see all)", category);
	return false;
}
