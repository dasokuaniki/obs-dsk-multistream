#pragma once

#include <obs.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace dsk {

enum class CanvasReconfigure { Reset, Replace, Busy, ResetFailed };

inline CanvasReconfigure reconfigureCanvasVideo(obs_canvas_t *canvas, obs_video_info &info, bool matchingFlags)
{
	// OBS 33 can reset an inactive canvas while other canvases are outputting.
	// Resolve the new query from the loaded runtime so the DLL still loads on OBS 32.
	using CanvasVideoActive = bool (*)(obs_canvas_t *);
#ifdef _WIN32
	static const auto canvasVideoActive = []() -> CanvasVideoActive {
		const HMODULE libobs = GetModuleHandleW(L"obs.dll");
		return libobs ? reinterpret_cast<CanvasVideoActive>(GetProcAddress(libobs, "obs_canvas_video_active"))
		              : nullptr;
	}();
#else
	constexpr CanvasVideoActive canvasVideoActive = nullptr;
#endif
	if (canvasVideoActive && canvasVideoActive(canvas))
		return CanvasReconfigure::Busy;
	if (!matchingFlags || (!canvasVideoActive && obs_video_active()))
		return CanvasReconfigure::Replace;
	if (obs_canvas_reset_video(canvas, &info))
		return CanvasReconfigure::Reset;
	// A new consumer can start between the query and reset. Keep the canvas
	// when OBS 33 declines the reset instead of detaching its scene and UUID.
	return canvasVideoActive ? CanvasReconfigure::ResetFailed : CanvasReconfigure::Replace;
}

} // namespace dsk
