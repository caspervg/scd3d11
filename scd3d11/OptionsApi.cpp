/*
 *  SCD3D11 - a free Direct3D 11 driver for SimCity 4's SimGL interface
 *  Copyright (C) 2026
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation, under
 *  version 2.1 of the License, or (at your option) any later version.
 */

#include "OptionsApi.h"

#include "Diagnostics.h"

#include <cIGZCOM.h>
#include <cIGZFrameWork.h>
#include <cRZCOMDllDirector.h>

namespace nSCD3D11::OptionsApi {
	namespace {
		// The plugin's renderer object with a reference to release, or null when it is not installed.
		cIOptionsAPIRenderer *Acquire() {
			cIGZFrameWork *const framework = RZGetFrameWork();
			cIGZCOM *const com = framework != nullptr ? framework->GetCOMObject() : nullptr;
			cIOptionsAPIRenderer *renderer = nullptr;
			// GZCOM hands the object back through an untyped pointer to the interface asked for.
			if (com == nullptr || !com->GetClassObject(GZCLSID_cOptionsAPIRenderer, GZIID_cIOptionsAPIRenderer,
			                                           reinterpret_cast<void **>(&renderer))) {
				return nullptr;
			}
			return renderer;
		}
	}

	bool Installed() {
		cIOptionsAPIRenderer *const renderer = Acquire();
		if (renderer == nullptr) return false;
		renderer->Release();
		return true;
	}

	OptionsAPIRenderer ChosenRenderer() {
		cIOptionsAPIRenderer *const renderer = Acquire();
		if (renderer == nullptr) return OptionsAPIRenderer::None;
		// GetVersion comes first in every version of the interface, and version 1 has GetRenderer.
		uint32_t const version = renderer->GetVersion();
		OptionsAPIRenderer chosen = version >= 1 ? renderer->GetRenderer() : OptionsAPIRenderer::None;
		renderer->Release();

		switch (chosen) {
			case OptionsAPIRenderer::Vulkan:
			case OptionsAPIRenderer::DirectX11:
			case OptionsAPIRenderer::Software:
			case OptionsAPIRenderer::LegacyHardware:
			case OptionsAPIRenderer::None:
				break;
			default:
				// A newer contract's value. SCD3D11 then decides as it would without the plugin.
				chosen = OptionsAPIRenderer::None;
				break;
		}

		// The answer stays the same until SC4 quits.
		static bool logged = false;
		if (!logged) {
			logged = true;
			Log(LogCategory::Doctor, "SC4 Options API asked SC4 for %s (renderer interface version %u)",
			    chosen == OptionsAPIRenderer::None ? "no renderer, leaving the driver to SC4" : RendererName(chosen),
			    version);
		}
		return chosen;
	}

	std::optional<OptionsAPIWindowMode> WindowMode() {
		cIGZFrameWork *const framework = RZGetFrameWork();
		cIGZCOM *const com = framework != nullptr ? framework->GetCOMObject() : nullptr;
		cIOptionsAPIScreen *screen = nullptr;
		// GZCOM hands the object back through an untyped pointer to the interface asked for.
		if (com == nullptr || !com->GetClassObject(GZCLSID_cOptionsAPIScreen, GZIID_cIOptionsAPIScreen,
		                                           reinterpret_cast<void **>(&screen))) {
			return std::nullopt;
		}
		uint32_t const version = screen->GetVersion();
		OptionsAPIWindowMode const mode = screen->GetWindowMode();
		screen->Release();

		static bool logged = false;
		if (!logged) {
			logged = true;
			Log(LogCategory::Window, "SC4 Options API window mode: %s (screen interface version %u)",
			    mode == OptionsAPIWindowMode::Fullscreen ? "fullscreen"
			    : mode == OptionsAPIWindowMode::Borderless ? "borderless"
			    : mode == OptionsAPIWindowMode::Windowed ? "windowed" : "unknown", version);
		}
		// A newer contract's value. SCD3D11 then decides as it would without the plugin.
		if (mode != OptionsAPIWindowMode::Fullscreen && mode != OptionsAPIWindowMode::Borderless &&
		    mode != OptionsAPIWindowMode::Windowed) {
			return std::nullopt;
		}
		return mode;
	}

}
