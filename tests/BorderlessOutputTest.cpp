#include "BorderlessOutput.h"

#include <cassert>

int main() {
	// Without an output window, the game window's own client area is the one that gets scaled.
	HWND const window = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 3840, 2160, nullptr, nullptr, nullptr, nullptr);
	assert(window != nullptr);
	nSCD3D11::BorderlessOutput output;
	output.SetRenderSize(1920, 1080);

	assert(output.GameCoordinates(window, WM_MOUSEMOVE, 0, MAKELPARAM(3839, 2159)) == MAKELPARAM(1919, 1079));
	// A captured drag left of the window stays outside it.
	assert(output.GameCoordinates(window, WM_MOUSEMOVE, 0, MAKELPARAM(-1, 0)) == MAKELPARAM(-1, 0));
	// Wheel messages use screen coordinates.
	assert(output.GameCoordinates(window, WM_MOUSEWHEEL, 0, MAKELPARAM(3000, 2000)) == MAKELPARAM(3000, 2000));
	assert(output.GameCoordinates(window, WM_SIZE, SIZE_RESTORED, MAKELPARAM(3840, 2160)) == MAKELPARAM(1920, 1080));

	DestroyWindow(window);
	return 0;
}
