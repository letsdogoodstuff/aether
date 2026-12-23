#pragma once

namespace aether::window {

// Turns the process, which has no bundle, into a program with a Dock icon and a menu bar, or one without.
void set_up_application(bool foreground);
// In front of all windows, with or without the keyboard.
void bring_to_front(void* ns_window, bool focus);

}  // namespace aether::window
