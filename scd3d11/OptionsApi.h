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

#include <OptionsAPIRenderer.h>
#include <OptionsAPIScreen.h>

#include <optional>

namespace nSCD3D11::OptionsApi {

	// SC4 Options API replaces SC4's Graphic Options window and has a renderer choice in it: Vulkan
	// (scvk), DirectX 11 (SCD3D11), Software and Legacy Hardware (SC4's own DirectX 7). It asks SC4 for
	// the chosen one at every start, so a driver other than SCD3D11 can be the player's choice rather
	// than a failed start. It also leaves SC4GraphicsOptions out, so that plugin's INI no longer changes
	// the game. Its answers are only there once SC4 has loaded the plugins.

	// Whether SC4 Options API is installed.
	bool Installed();

	// The renderer SC4 Options API asked SC4 for at this start. None when the plugin is not installed,
	// when it asked for nothing (a -d switch picks the driver then) or when its answer is one this
	// SCD3D11 does not know. Logged the first time.
	OptionsAPIRenderer ChosenRenderer();

	// The window mode chosen in SC4 Options API, which then decides in place of Borderless in SCD3D11.ini.
	// Borderless is a window without a frame covering the main monitor, and Windowed only comes with a
	// windowed mode from SC4, as with -w. Empty when the plugin is not installed or its answer is one this
	// SCD3D11 does not know. Read again each time, since the plugin keeps it in a file. Logged the first time.
	std::optional<OptionsAPIWindowMode> WindowMode();

	// A renderer as the Graphic Options window names it, such as DirectX 11. Inline, so the doctor's
	// tests can use it without the game.
	inline char const *RendererName(OptionsAPIRenderer renderer) {
		switch (renderer) {
			case OptionsAPIRenderer::Vulkan: return "Vulkan";
			case OptionsAPIRenderer::DirectX11: return "DirectX 11";
			case OptionsAPIRenderer::Software: return "Software";
			case OptionsAPIRenderer::LegacyHardware: return "Legacy Hardware";
			case OptionsAPIRenderer::None: return "none";
		}
		return "unknown";
	}

}
