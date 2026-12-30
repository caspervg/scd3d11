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

#include <algorithm>
#include <cstdint>
#include <windows.h>

namespace nSCD3D11 {
	// SC4 uses the client size for layout and backing store copies. Keep its window at the
	// render resolution and give DXGI a monitor-sized owned window only when scaling.
	class BorderlessOutput {
	public:
		// CreateWindowExA sends WM_SIZE before the driver has a back buffer.
		void SetRenderSize(uint32_t width, uint32_t height) {
			renderWidth = static_cast<int>(width);
			renderHeight = static_cast<int>(height);
		}

		static HWND Window(HWND game) {
			HWND const output = static_cast<HWND>(GetPropA(game, kOutputProperty));
			return output != nullptr ? output : game;
		}

		HWND Create(HWND game, RECT const &monitor) const {
			int const width = monitor.right - monitor.left;
			int const height = monitor.bottom - monitor.top;
			if (!NeedsScaling(width, height)) return game;

			// Device recovery keeps both windows.
			HWND const existing = Window(game);
			if (existing != game) return existing;

			WNDCLASSA windowClass{};
			windowClass.style = CS_DBLCLKS;
			windowClass.lpfnWndProc = OutputWindowProcedure;
			windowClass.hInstance = GetModuleHandleA(nullptr);
			windowClass.lpszClassName = kClassName;
			if (!RegisterClassA(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;

			HWND const output = CreateWindowExA(
				WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, kClassName, "", WS_POPUP | WS_CLIPSIBLINGS,
				monitor.left, monitor.top, width, height, game, nullptr, windowClass.hInstance, nullptr);
			if (output == nullptr) return nullptr;
			if (!SetPropA(game, kOutputProperty, output)) {
				DWORD const error = GetLastError();
				DestroyWindow(output);
				SetLastError(error);
				return nullptr;
			}
			ShowWindow(output, SW_SHOWNOACTIVATE);
			return output;
		}

		static void Destroy(HWND game) {
			HWND const output = Window(game);
			if (output != game) DestroyWindow(output);
		}

		static void Unregister() {
			UnregisterClassA(kClassName, GetModuleHandleA(nullptr));
		}

		// Map once at the game window. Captured drags arrive there directly, while
		// other mouse messages come through the output window at the same origin.
		LPARAM GameCoordinates(HWND game, UINT message, WPARAM wParam, LPARAM lParam) const {
			if (message == WM_SIZE && wParam != SIZE_MINIMIZED && NeedsScaling(LOWORD(lParam), HIWORD(lParam))) {
				return MAKELPARAM(renderWidth, renderHeight);
			}

			// Wheel and context menu messages already use screen coordinates.
			bool const clientPoint = (message >= WM_MOUSEMOVE && message <= WM_MBUTTONDBLCLK) ||
			                         (message >= WM_XBUTTONDOWN && message <= WM_XBUTTONDBLCLK) ||
			                         message == WM_MOUSEHOVER;
			if (!clientPoint) return lParam;

			RECT client{};
			if (!GetClientRect(Window(game), &client) || !NeedsScaling(client.right, client.bottom)) return lParam;
			return MAKELPARAM(MapAxis(static_cast<int16_t>(LOWORD(lParam)), client.right, renderWidth),
			                  MapAxis(static_cast<int16_t>(HIWORD(lParam)), client.bottom, renderHeight));
		}

	private:
		static constexpr char kClassName[] = "SCD3D11.BorderlessOutput";
		static constexpr char kOutputProperty[] = "SCD3D11.OutputWindow";
		int renderWidth = 0;
		int renderHeight = 0;

		bool NeedsScaling(int width, int height) const {
			return renderWidth > 0 && renderHeight > 0 && width > 0 && height > 0 &&
			       (width != renderWidth || height != renderHeight);
		}

		static int MapAxis(int position, int client, int render) {
			// Round down outside the window too, so a drag at -1 stays outside.
			int64_t const product = static_cast<int64_t>(position) * render;
			int64_t const mapped = (product < 0 ? product - client + 1 : product) / client;
			return static_cast<int>(std::clamp<int64_t>(mapped, INT16_MIN, INT16_MAX));
		}

		static LRESULT CALLBACK OutputWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
			HWND const game = GetWindow(window, GW_OWNER);
			if (game == nullptr) return DefWindowProcA(window, message, wParam, lParam);
			switch (message) {
				case WM_NCDESTROY:
					if (Window(game) == window) RemovePropA(game, kOutputProperty);
					break;
				case WM_MOUSEACTIVATE:
					if (GetForegroundWindow() != game) SetForegroundWindow(game);
					return MA_NOACTIVATE;
				case WM_SETCURSOR:
					return SendMessageA(game, message, reinterpret_cast<WPARAM>(game), lParam);
				case WM_MOUSEHOVER:
				case WM_MOUSELEAVE:
				case WM_CONTEXTMENU:
				case WM_CLOSE:
					return SendMessageA(game, message, wParam, lParam);
				default:
					if (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) {
						return SendMessageA(game, message, wParam, lParam);
					}
			}
			return DefWindowProcA(window, message, wParam, lParam);
		}
	};
}
