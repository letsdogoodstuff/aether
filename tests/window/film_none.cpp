#include "film.h"

// Where no video can be written yet. The cases that would come here are skipped.
namespace test {

std::vector<Frame> decode(const std::filesystem::path&) { return {}; }
std::vector<float> decode_sound(const std::filesystem::path&) { return {}; }

}  // namespace test
