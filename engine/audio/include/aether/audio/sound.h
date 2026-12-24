#pragma once

// The sounds of a scene::World: entities with an AudioSource, and one-off sounds. Sounds keep their place in ticks,
// whether anyone hears them or not; a Feed gives a mixer what its listener hears. Nothing here is thread-safe.

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "aether/audio/mixer.h"
#include "aether/scene/world.h"

namespace aether::audio {

using ClipSource = std::function<Result<std::shared_ptr<const Clip>>(std::string_view path)>;

struct Ears {
    float left = 0, right = 0;
};
// min/clamp(d, min, max), fading linearly to 0 over the last fifth before max; 0 beyond it.
float attenuation(float distance, float min_distance, float max_distance);
// Constant power from `side` (-1 left, 1 right); the far ear keeps at least a quarter of the near one.
Ears pan(float side);

struct Listener {
    EntityId entity{};  // 0: none, or a window's view
    Vec3 position{};
    Vec3 right{1, 0, 0};
};
// The AudioListener with the lowest ID, or else the camera that pictures are taken with; with neither, the origin.
// Without an AudioListener the ears keep the camera's direction and stand on its view axis as deep as the
// CharacterController nearest to that axis; with none in front of it, or one within 1.5 m of the camera, at the camera.
// `eased`, kept from tick to tick, lets the ears take half a second to go over to another character; a cut jumps.
struct Ease {
    EntityId camera{}, character{};
    Vec3 eye{}, ahead{};
    float depth = 0, offset = 0;  // offset: how far from the new character's depth the ears still are
    int left = 0;                 // ticks of the change still to go
};
Listener listener_of(const scene::World& scene, Ease* ease = nullptr, bool advance = false);

struct Sound {
    std::string path;  // of the clip
    float volume = 1, pitch = 1, min_distance = 1, max_distance = 50;
    bool loop = false, spatial = true;
    bool while_paused = false;  // goes on while the game is paused: a click in a menu, its music
};

struct Voice {
    std::uint64_t id = 0;
    EntityId entity{};  // that it follows; 0: at `position`
    bool source = false;  // of the entity's AudioSource
    Vec3 position{};
    Sound sound;
    std::shared_ptr<const Clip> clip;
    std::uint64_t at = 0, step = 0;  // see step_of
    bool fresh = true;  // not yet through a tick
    bool gone_on = false;  // past its beginning
};

struct Heard {
    Ears ears;  // with the volume
    std::optional<float> distance;
};

struct Problem {
    EntityId entity{};
    std::string clip, message;
};

// An entity's AudioSource as the sounds have it.
struct Source {
    float restart = 0;
    std::string clip;
    std::uint64_t voice = 0;  // 0: none yet
    std::string problem;
};

// All that the sounds of a run are, for a saved game. Places in clips are whole: a sound goes on from the very sample.
struct KeptSounds {
    std::vector<Voice> voices;  // by id; without `clip` and `step`, which the clip and the pitch give
    std::map<EntityId, Source> sources;
    std::set<std::uint64_t> ran_out;
    std::uint64_t next = 1;
    std::uint32_t frames = 0;
    bool paused = false;  // the game was, in the last tick
};

class Sounds {
public:
    explicit Sounds(ClipSource clips) : clips_(std::move(clips)) {}
    // Lets the voices go on by the tick before, of `frames` output frames, and then follows the scene: new sources,
    // another restart or clip, what is gone. What starts here begins with this tick's frames.
    // While the game is `paused`, only voices that say while_paused go on; the others keep their place and are not
    // heard, and no AudioSource starts.
    void tick(const scene::World& scene, std::uint32_t frames, bool paused = false);
    // Whether a voice stood still in the last tick: it is not to be heard.
    bool held(const Voice& voice) const { return paused_ && !voice.sound.while_paused; }
    // A one-off sound that begins with the next tick. `entity` is followed; without one and with `position` it stays there.
    Result<std::uint64_t> play(const Sound& sound, EntityId entity, std::optional<Vec3> position);
    // Of the one-off sounds (not those of an AudioSource) at most `most` stay: the quietest to `listener` go, the oldest
    // of equally quiet ones first. Returns how many went.
    std::size_t limit(std::size_t most, const scene::World& scene, const Listener& listener);
    // One voice, those of an entity, or all. Returns how many.
    std::size_t stop(std::optional<std::uint64_t> voice, EntityId entity);

    const std::vector<Voice>& voices() const { return voices_; }  // by id
    bool ran_out(std::uint64_t voice) const { return ran_out_.contains(voice); }  // in the last tick
    std::vector<Problem> problems() const;
    KeptSounds kept() const;
    // In place of all. A voice whose clip cannot be had is left out, and named in the answer.
    std::vector<std::string> restore(KeptSounds kept);
    static Heard hear(const Voice& voice, const scene::World& scene, const Listener& listener);

private:
    Voice* find(std::uint64_t id);
    std::uint64_t add(Voice voice);

    ClipSource clips_;
    std::vector<Voice> voices_;
    std::map<EntityId, Source> sources_;
    std::set<std::uint64_t> ran_out_;
    std::uint64_t next_ = 1;
    std::uint32_t frames_ = 0;  // of the last tick
    bool paused_ = false;       // and whether the game was in it
};

// What one mixer has been told. At most kVoices sound at once: the loudest; a one-off that loses its place is gone,
// a loop comes back at the right point when there is room.
class Feed {
public:
    // Brings the mixer in line, after a tick. `glide`: output frames over which gains move to their new values.
    void follow(const Sounds& sounds, const scene::World& scene, const Listener& listener, Sink& sink, std::uint32_t glide);
    // Stops everything, with the ramp, and starts over at the next follow().
    void clear(Sink& sink);
    std::uint64_t serial_of(std::uint64_t voice) const;  // 0: not sounding

private:
    struct Sent {
        std::uint64_t serial = 0;
        float left = 0, right = 0;
        std::uint64_t step = 0;
        bool loop = false, spatial = false;
    };
    std::map<std::uint64_t, Sent> sent_;  // by voice
    std::set<std::uint64_t> dropped_;
    std::uint64_t next_serial_ = 1;
};

}  // namespace aether::audio
