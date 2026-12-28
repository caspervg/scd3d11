/*
 *  SCD3D11 - a free Direct3D 11 driver for SimCity 4's SimGL interface
 *  Copyright (C) 2026
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation, under
 *  version 2.1 of the License, or (at your option) any later version.
 */

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

class cIGZCmdLine;

// SCD3D11's settings. Each is looked up on SC4's command line first (-Name or
// -Name:value) and then in SCD3D11.ini next to the DLL (Name=value under
// [SCD3D11]), so the INI holds a player's usual settings and a switch
// overrides them for one session.
namespace nSCD3D11::Settings {
	// Every setting, read once by Load. Until then, and in the tests, the
	// defaults below apply.
	// GPU=high-performance, the default. GPU=default: the GPU Windows picks. GPU=<n>: the nth GPU in the
	// doctor's list, from 1.
	struct GpuChoice {
		bool systemDefault = false;
		uint32_t number = 0;
	};

	// MaxFPS=screen, the default: twice the refresh rate of the screen, when VSync is off. MaxFPS=off: no limit.
	// MaxFPS=<n>: n frames a second, from 10 to 1000, with VSync on or off.
	struct FrameLimitChoice {
		bool screen = true;
		uint32_t fps = 0;
	};

	struct Values {
		bool liveShadows = false;
		bool networkShadowMasks = false;
		bool vsync = true;
		// With VSync off, a windowed or borderless frame replaces the one on screen at once and can tear.
		// Off: Windows shows the newest frame at the next refresh, which costs no frame rate.
		bool tearing = false;
		FrameLimitChoice maxFps;
		// A monitor-sized window. It needs no -f, SCD3D11 turns full screen on, and wins over -w.
		bool borderless = false;
		bool flipModel = true;
		GpuChoice gpu;
		bool viewportCull = true;
		// BATDepthShift=on: at the two closest zooms, depth-test prerendered models as if their LOD stood
		// BATDepthShiftCm closer to the camera, so the ground cannot cut into them.
		bool batDepthShift = false;
		// BATDepthShiftCm=1-50: measured along the ground.
		uint32_t batDepthShiftCm = 30;
		// Depth16=on: round every depth onto a 16-bit grid before it is tested and written, as SC4's DirectX 7
		// driver got a 16-bit depth buffer. SC4 layers the ground's overlays 1/65536 apart and relies on
		// near-equal depths tying, so a finer buffer lets them z-fight. The stencil stays.
		bool depth16 = true;
		bool reshade = true;
		bool drawStats = false;
		// LogLevel=trace.
		bool traceLog = false;
		// Doctor=on: also log every DLL and plugin setting the doctor looked at.
		bool doctor = false;
		// DoctorDialog=off: keep the doctor's problems out of SC4's own dialog, in the log only.
		bool doctorDialog = true;
		// UpdateCheck=off: do not ask GitHub, at most once a day, whether a newer SCD3D11 is out.
		bool updateCheck = true;
		// DriverThreading=off: create the device with D3D11_CREATE_DEVICE_PREVENT_INTERNAL_THREADING_OPTIMIZATIONS,
		// so the display driver runs SC4's commands on SC4's own thread instead of a worker of its own.
		bool driverThreading = true;
		// CrashDump=on: write a full-memory dump to %LOCALAPPDATA%\SCD3D11\CrashDumps on the first crash while
		// SCD3D11 renders, before SC4's own exception report. Several GB each.
		bool crashDump = false;
		// AMDCrashFix=off: leave AMD's D3D11 driver unpatched. See AmdRingFix.h.
		bool amdCrashFix = true;
		// VertexCacheSegments=1-16: how many segments the vertex cache keeps.
		uint32_t vertexCacheSegments = 8;
		// VertexCacheSize=4-64: each vertex cache segment's size in MB.
		uint32_t vertexCacheSizeMB = 16;
	};

	// Reads every setting from SC4's command line (may be null) and the INI.
	// Called once from the COM director's OnStart, before SC4 starts the
	// threads that read them, so they need no locking.
	void Load(cIGZCmdLine *commandLine);

	Values const &Get();

	// A value Load could not read and ignored, for the doctor. The source is "command line" or "SCD3D11.ini".
	struct Rejection {
		std::string name;
		std::string value;
		std::string source;
	};

	std::vector<Rejection> const &Rejected();

	// Exposed for tests: reads value as a flag the way sc4-dll-utilities does
	// (on/off, true/false, enabled/disabled, 1/0, any case), with an empty
	// value - a bare -Name - meaning on. False when it is none of those.
	bool ParseFlag(std::string_view value, bool &flag);

	// Exposed for tests: MaxFPS=screen, MaxFPS=off or MaxFPS=<n>.
	bool ParseFrameLimit(std::string_view value, FrameLimitChoice &limit);

	// Exposed for tests: reads value as a whole number from minimum to
	// maximum, digits only. False when it is anything else.
	bool ParseNumber(std::string_view value, uint32_t minimum, uint32_t maximum, uint32_t &number);
} // namespace nSCD3D11::Settings
