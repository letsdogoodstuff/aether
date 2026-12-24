#include "display.h"

#include <SDL3/SDL.h>

namespace test {

std::vector<std::size_t> displays_for_windows() {
    SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");  // or this would take the keyboard from the user
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return {};
    std::vector<double> hz;
    int count = 0;
    SDL_DisplayID* const all = SDL_GetDisplays(&count);  // the main one first
    for (int i = 0; all != nullptr && i < count; ++i) {
        const SDL_DisplayMode* const mode = SDL_GetCurrentDisplayMode(all[i]);
        hz.push_back(mode != nullptr ? static_cast<double>(mode->refresh_rate) : 0);
    }
    SDL_free(all);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return displays_for_windows(hz);
}

}  // namespace test
