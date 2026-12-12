#include <pebble.h>

//
// C entrypoint
//
// Wires together the Pebble OS lifecycle and the Moddable Alloy runtime.
// Weather requests (pebble/message) and health reads (pebble/health) are
// both handled natively on the Alloy side.

int main(void) {
	APP_LOG(APP_LOG_LEVEL_INFO, "=== BUILD MARKER: V96_FIX_WEATHER_AND_BOOT_TIME ===");

	Window *w = window_create();
	window_stack_push(w, true);

	// Start the Alloy runtime.
	moddable_createMachine(NULL);

	window_destroy(w);
}
