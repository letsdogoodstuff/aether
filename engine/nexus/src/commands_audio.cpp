// Sound in the simulation, and the commands that ask and tell it.

#include <algorithm>
#include <chrono>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>

#include "aether/audio/sound.h"
#include "aether/platform/files.h"
#include "internal.h"
#include "letters.h"
#ifdef AETHER_WINDOW
#include "aether/window/control.h"
#endif

#define AETHER_CHECK(expression) \
    if (auto checked = (expression); !checked) return fail(std::move(checked.error()))

namespace aether::nexus {
namespace {

namespace fs = std::filesystem;
constexpr double kMaxCaptureSeconds = 60;
constexpr std::size_t kMaxVoices = 4096;       // that keep time, heard or not
constexpr std::size_t kBlock = audio::kRate / 10;  // of the measured levels: 0.1 s

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// The sound files of the project, for the error that names what there is.
std::vector<std::string> sound_files(const fs::path& project) {
    std::vector<std::string> out;
    std::error_code error;
    std::size_t seen = 0;
    for (auto it = fs::recursive_directory_iterator(project, fs::directory_options::skip_permission_denied, error);
         !error && it != fs::recursive_directory_iterator() && seen < 20'000; it.increment(error), ++seen) {
        const std::string name = it->path().filename().string();
        if (name.starts_with('.')) {
            std::error_code ignored;
            if (it->is_directory(ignored)) it.disable_recursion_pending();
            continue;
        }
        const std::string extension = lower(it->path().extension().string());
        if (extension == ".wav" || extension == ".mp3" || extension == ".flac" || extension == ".ogg")
            out.push_back(it->path().lexically_relative(project).generic_string());
    }
    std::ranges::sort(out);
    return out;
}

std::string no_such_clip(const fs::path& project, std::string_view wanted) {
    const std::vector<std::string> names = sound_files(project);
    if (names.empty()) return "the project has no wav, mp3, flac or ogg file; built in are asset:step, asset:hit, asset:door and others";
    const std::string file = lower(fs::path(wanted).filename().string());
    std::vector<std::pair<std::size_t, std::string_view>> near;
    for (const std::string& name : names) near.emplace_back(letters_apart(file, lower(fs::path(name).filename().string())), name);
    std::ranges::sort(near);
    std::string out = "nearest of the project's sounds:";
    for (std::size_t i = 0; i < std::min<std::size_t>(near.size(), 5); ++i) out += std::format("{} {}", i ? "," : "", near[i].second);
    return out;
}

struct Direct final : audio::Sink {
    explicit Direct(audio::Mixer& m) : mixer(m) {}
    void send(const audio::Command& command, std::shared_ptr<const audio::Clip> clip) override {
        if (clip) held.push_back(std::move(clip));
        mixer.apply(command);
    }
    audio::Mixer& mixer;
    std::vector<std::shared_ptr<const audio::Clip>> held;
};

std::uint32_t frames_of(std::uint64_t tick, double dt) {
    const auto upto = [&](std::uint64_t t) { return std::llround(static_cast<double>(t) * dt * audio::kRate); };
    return static_cast<std::uint32_t>(upto(tick) - upto(tick - 1));
}

// The mix of the ticks that run while a window is recorded, each stamped with when it ran. Made and fed on the engine's
// thread; take() is for the window's.
class Tap {
public:
    using Time = std::chrono::steady_clock::time_point;

    void tick(const audio::Sounds& sounds, const scene::World& world, const audio::Listener& listener, float master, std::uint32_t frames) {
        if (!mixer_) mixer_ = std::make_unique<audio::Mixer>(master), sink_ = std::make_unique<Direct>(*mixer_);
        feed_.follow(sounds, world, listener, *sink_, frames);
        std::vector<float> mixed(2 * std::size_t{frames});
        mixer_->render(mixed.data(), frames);
        mixer_->forget_released(mixer_->released().size());
        Block block{.at = std::chrono::steady_clock::now(), .samples = {}};
        block.samples.reserve(mixed.size());
        for (const float value : mixed) block.samples.push_back(static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f)));
        const std::lock_guard lock(mutex_);
        blocks_.push_back(std::move(block));
    }

    // The run was discarded: what sounded stops, and the next run's voices are new ones.
    void reset() {
        if (sink_) feed_.clear(*sink_);
    }

    // Blocks follow each other without a seam as long as they ran within 50 ms of that; a longer break is silence.
    void take(Time origin, double until, bool last, std::vector<std::int16_t>& out) {
        const auto end = static_cast<std::int64_t>(std::llround(std::max(0.0, until) * audio::kRate));
        const auto silence_to = [&](std::int64_t at) {
            if (at > given_) out.insert(out.end(), static_cast<std::size_t>(2 * (at - given_)), 0), given_ = at;
        };
        const std::lock_guard lock(mutex_);
        while (!blocks_.empty()) {
            const Block& block = blocks_.front();
            const auto length = static_cast<std::int64_t>(block.samples.size() / 2);
            std::int64_t at = std::llround(std::chrono::duration<double>(block.at - origin).count() * audio::kRate);
            if (next_ && std::abs(at - *next_) <= audio::kRate / 20) at = *next_;
            if (at >= end) break;
            next_ = at + length;
            silence_to(at);
            const std::int64_t from = std::max<std::int64_t>(0, given_ - at), to = std::min(length, last ? end - at : length);
            if (from < to) out.insert(out.end(), block.samples.begin() + 2 * from, block.samples.begin() + 2 * to), given_ += to - from;
            blocks_.pop_front();
        }
        // Nothing ran for a while, as when paused: the file's two tracks must not drift apart.
        silence_to(last ? end : end - static_cast<std::int64_t>(audio::kRate / 4));
    }

private:
    struct Block {
        Time at;
        std::vector<std::int16_t> samples;
    };
    std::unique_ptr<audio::Mixer> mixer_;
    std::unique_ptr<Direct> sink_;
    audio::Feed feed_;
    std::mutex mutex_;
    std::deque<Block> blocks_;
    std::int64_t given_ = 0;
    std::optional<std::int64_t> next_;
};

}  // namespace

class AudioSystem final : public SimSystem {
public:
    explicit AudioSystem(Engine::Impl& engine) : engine_(engine) {}
    Json save() const;
    Result<void> load(const Json& saved, std::vector<std::string>& warnings);
    std::string_view name() const override { return "audio"; }

    bool playing() const { return sounds_ && !sounds_->voices().empty(); }
    // audio.play with `keep`: these go on through game.load_level.
    void keep(std::uint64_t voice) { kept_.insert(voice); }
    const audio::Voice* kept(std::string_view clip) const {
        if (sounds_)
            for (const audio::Voice& v : sounds_->voices())
                if (kept_.contains(v.id) && v.sound.path == clip) return &v;
        return nullptr;
    }

    std::size_t stop_kept() {
        std::size_t stopped = 0;
        for (const std::uint64_t voice : kept_) stopped += sounds().stop(voice, EntityId{});
        kept_.clear();
        return stopped;
    }

    // The run goes into another scene: the kept sounds go on from where they are, at the volume they had.
    bool carry_over() {
        if (!sounds_) return false;
        audio::KeptSounds all = sounds_->kept();
        std::erase_if(all.voices, [&](const audio::Voice& v) { return !kept_.contains(v.id); });
        if (all.voices.empty()) return false;
        all.sources.clear();
        all.ran_out.clear();
        sounds_->restore(std::move(all));
        // The others stop now; the device and a recording go on with these.
        if (output_) feed_.follow(*sounds_, scene::World{}, audio::Listener{}, *output_, 0);
        return true;
    }

    void reset() override {
        ease_ = {};
        if (engine_.changing_level && carry_over()) return;
        kept_.clear();
        if (const auto tap = tap_.lock()) tap->reset();
        sounds_.reset();
        if (output_) feed_.clear(*output_);
    }

    void tick(SimContext& context) override {
        const std::uint32_t frames = frames_of(context.tick(), context.dt());
        sounds().tick(context.world(), frames, engine_.sim.frozen);
        for (const audio::Problem& p : sounds_->problems())
            if (told_[p.clip] != p.message) {
                told_[p.clip] = p.message;
                engine_.logger.log(LogLevel::warn, "audio", p.clip + ": " + p.message);
            }
        const audio::Listener ears = device_listener(context.world(), true);
        if (const auto tap = tap_.lock()) tap->tick(*sounds_, context.world(), ears, master_, frames);
        // A step of a paused run makes no sound.
        if (output_ && !paused_ && engine_.sim.state == Simulation::State::playing)
            feed_.follow(*sounds_, context.world(), ears, *output_, frames);
    }

    // Between ticks: what the device has to hear of play and pause, and what it has done with.
    void follow() {
        if (!output_) return;
        output_->collect();
        const bool pause = engine_.sim.state != Simulation::State::playing || engine_.filming.on;  // a film makes no noise
        if (pause == paused_) return;
        paused_ = pause;
        if (pause) {
            paused_at_ = engine_.sim.tick;
            output_->send({.type = audio::Command::Type::pause});
            return;
        }
        // Ticks were stepped meanwhile: every sound has gone on, so start them where they are now.
        if (engine_.sim.tick != paused_at_) feed_.clear(*output_);
        output_->send({.type = audio::Command::Type::resume});
        if (sounds_ && engine_.sim.world) feed_.follow(*sounds_, *engine_.sim.world, device_listener(*engine_.sim.world), *output_, 0);
    }
    bool outdated() const { return output_ && paused_ != (engine_.sim.state != Simulation::State::playing); }

    Result<void> open_device(bool silent) {
        auto opened = audio::Output::open(silent);
        if (!opened) return fail(std::move(opened.error()));
        output_ = std::move(*opened);
        return {};
    }
    bool has_device() const { return output_ != nullptr; }

    std::uint64_t next_capture() { return ++captures_; }
    void set_tap(std::shared_ptr<Tap> tap) { tap_ = std::move(tap); }
    std::size_t most_sounds() const { return most_; }

    audio::Sounds& sounds() {
        if (!sounds_) {
            sounds_ = std::make_unique<audio::Sounds>([this](std::string_view path) { return clip(path); });
            read_settings();
            told_.clear();
            if (output_) output_->send({.type = audio::Command::Type::master, .left = master_});
        }
        return *sounds_;
    }
    const audio::Sounds* present() const { return sounds_.get(); }
    float master() const { return sounds_ ? master_ : 1.0f; }
    // audio.volume: until the run starts again, which takes audio.json's.
    void set_master(float volume) {
        sounds();  // reads audio.json's now rather than over this later
        master_ = volume;
        if (output_) output_->send({.type = audio::Command::Type::master, .left = master_});
    }

    // Decoded once, and again if the file has changed since.
    Result<std::shared_ptr<const audio::Clip>> clip(std::string_view reference) {
        if (reference.starts_with("asset:")) {
            auto& made = builtins_[std::string(reference)];
            if (!made) made = audio::builtin_clip(reference.substr(6));
            if (made) return made;
            builtins_.erase(std::string(reference));
            std::string names;
            for (const std::string_view name : audio::builtin_clip_names()) names += std::format("{}asset:{}", names.empty() ? "" : ", ", name);
            return fail({.code = ErrorCode::not_found, .message = "there is no such built-in clip", .hint = "Built in: " + names});
        }
        const auto path = platform::resolve_within(engine_.options.project, fs::path(reference));
        if (!path) return fail(path.error());
        std::error_code error;
        const auto written = fs::last_write_time(*path, error);
        const auto bytes = error ? 0 : fs::file_size(*path, error);
        if (error || !fs::is_regular_file(*path, error)) {
#ifdef AETHER_SHIPPED
            // By name in the log: in a game this is a file that the export did not see.
            engine_.logger.log(LogLevel::warn, "audio", "there is no clip " + std::string(reference.substr(0, 200)));
#endif
            return fail({.code = ErrorCode::not_found, .message = "there is no such clip", .hint = no_such_clip(engine_.options.project, reference)});
        }
        Cached& cached = cache_[path->string()];
        if (cached.clip && cached.written == written && cached.bytes == bytes) return cached.clip;
        auto loaded = audio::load_clip(*path);
        if (!loaded) return fail(std::move(loaded.error()));
        cached = {written, bytes, *loaded};
        return std::move(*loaded);
    }

private:
    std::map<std::string, std::shared_ptr<const audio::Clip>> builtins_;

    struct Cached {
        fs::file_time_type written{};
        std::uintmax_t bytes = 0;
        std::shared_ptr<const audio::Clip> clip;
    };

    // What is seen is where one hears: a view that was flown away from the scene listens itself.
    audio::Listener device_listener(const scene::World& world, bool advance = false) {
#ifdef AETHER_WINDOW
        if (engine_.window) {
            const window::Status status = engine_.window->status();
            if (status.flying) {
                const Mat4& m = status.camera.transform;
                return {.position = {m.m[12], m.m[13], m.m[14]}, .right = {m.m[0], m.m[1], m.m[2]}};
            }
        }
#endif
        return heard(world, advance);
    }

public:
    // Where the running world is heard from; `advance` once a tick.
    audio::Listener heard(const scene::World& world, bool advance = false) {
        return audio::listener_of(world, engine_.sim.world && &world == &*engine_.sim.world ? &ease_ : nullptr, advance);
    }

private:
    audio::Ease ease_;
    std::set<std::uint64_t> kept_;  // voices

    // <project>/audio.json: {"master_volume": 1, "max_sounds": 64}.
    void read_settings() {
        master_ = 1;
        most_ = 64;
        std::ifstream file(engine_.options.project / "audio.json", std::ios::binary);
        if (!file) return;
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const auto parsed = parse_json(text);
        const auto read = [&](std::string_view key, double least, double most, auto& into) {
            const Json* value = parsed ? parsed->find(key) : nullptr;
            if (parsed && !value) return;
            const auto number = value ? value->as_number() : std::nullopt;
            if (number && *number >= least && *number <= most) into = static_cast<std::remove_reference_t<decltype(into)>>(*number);
            else engine_.logger.log(LogLevel::warn, "audio", std::format("audio.json: \"{}\" must be a number from {} to {}; the default is used", key, least, most));
        };
        read("master_volume", 0, 4, master_);
        read("max_sounds", 1, static_cast<double>(kMaxVoices), most_);
    }

    Engine::Impl& engine_;
    std::map<std::string, Cached> cache_;
    std::unique_ptr<audio::Sounds> sounds_;  // of this run
    float master_ = 1;
    std::size_t most_ = 64;  // one-off sounds at once
    std::weak_ptr<Tap> tap_;
    std::map<std::string, std::string> told_;
    audio::Feed feed_;  // of the device
    std::unique_ptr<audio::Output> output_;
    bool paused_ = false;
    std::uint64_t paused_at_ = 0;
    std::uint64_t captures_ = 0;
};

// ---- saved games

Json AudioSystem::save() const {
    if (!sounds_) return Json();
    const audio::KeptSounds kept = sounds_->kept();
    Json::Array voices, sources, ran_out;
    for (const audio::Voice& v : kept.voices) {
        const audio::Sound& s = v.sound;
        Json one(Json::Object{{"id", v.id}, {"entity", v.entity.value}, {"source", v.source},
                                           {"position", Json(Json::Array{v.position.x, v.position.y, v.position.z})}, {"clip", s.path},
                                           {"volume", s.volume}, {"pitch", s.pitch}, {"min", s.min_distance}, {"max", s.max_distance},
                                           {"loop", s.loop}, {"spatial", s.spatial}, {"while_paused", s.while_paused}, {"at", v.at}, {"fresh", v.fresh}, {"gone_on", v.gone_on}});
        if (kept_.contains(v.id)) one.set("keep", true);
        voices.push_back(std::move(one));
    }
    for (const auto& [id, s] : kept.sources) sources.push_back(Json(Json::Array{id.value, s.restart, s.clip, s.voice, s.problem}));
    for (const std::uint64_t id : kept.ran_out) ran_out.push_back(id);
    return Json(Json::Object{{"voices", Json(std::move(voices))}, {"sources", Json(std::move(sources))}, {"ran_out", Json(std::move(ran_out))},
                             {"next", kept.next}, {"frames", std::uint64_t{kept.frames}}, {"paused", kept.paused}});
}

Result<void> AudioSystem::load(const Json& saved, std::vector<std::string>& warnings) {
    if (saved.is_null()) return {};
    bool good = true;
    static const Json kNothing;
    const auto at = [&](const Json& object, std::string_view key) -> const Json& {
        const Json* found = object.find(key);
        good = good && found;
        return found ? *found : kNothing;
    };
    const auto whole = [&](const Json& v, std::uint64_t most = std::uint64_t{1} << 62) {
        const auto n = v.as_uint();
        good = good && n && *n <= most;
        return good ? *n : 0;
    };
    const auto number = [&](const Json& v) {
        const auto n = v.as_number();
        good = good && n && std::abs(*n) <= 1e9;
        return good ? static_cast<float>(*n) : 0;
    };
    const auto text = [&](const Json& v) {
        good = good && v.as_string() && v.as_string()->size() <= 4096;
        return good ? *v.as_string() : std::string();
    };
    const auto flag = [&](const Json& v) {
        good = good && v.as_bool().has_value();
        return v.as_bool().value_or(false);
    };
    const auto list = [&](const Json& v) -> const Json::Array& {
        static const Json::Array kNone;
        good = good && v.as_array() && v.as_array()->size() <= kMaxVoices;
        return good ? *v.as_array() : kNone;
    };
    audio::KeptSounds kept;
    std::uint64_t last = 0;
    for (const Json& one : list(at(saved, "voices"))) {
        audio::Voice v;
        v.id = whole(at(one, "id"));
        v.entity = EntityId{whole(at(one, "entity"), std::numeric_limits<std::uint64_t>::max())};
        v.source = flag(at(one, "source"));
        const Json::Array& p = list(at(one, "position"));
        good = good && p.size() == 3;
        if (good) v.position = {number(p[0]), number(p[1]), number(p[2])};
        v.sound = {.path = text(at(one, "clip")), .volume = number(at(one, "volume")), .pitch = number(at(one, "pitch")),
                   .min_distance = number(at(one, "min")), .max_distance = number(at(one, "max")), .loop = flag(at(one, "loop")),
                   .spatial = flag(at(one, "spatial"))};
        if (const Json* w = one.find("while_paused")) v.sound.while_paused = flag(*w);
        v.at = whole(at(one, "at"), std::numeric_limits<std::uint64_t>::max() / 2);
        v.fresh = flag(at(one, "fresh"));
        v.gone_on = flag(at(one, "gone_on"));
        good = good && v.id > last && v.sound.pitch > 0 && v.sound.pitch <= 100;  // ascending, as they are looked up
        last = v.id;
        if (!good) break;
        if (const Json* k = one.find("keep"); k && flag(*k)) kept_.insert(v.id);
        kept.voices.push_back(std::move(v));
    }
    for (const Json& one : list(at(saved, "sources"))) {
        const Json::Array& a = list(one);
        good = good && a.size() == 5;
        if (!good) break;
        kept.sources[EntityId{whole(a[0], std::numeric_limits<std::uint64_t>::max())}] = {number(a[1]), text(a[2]), whole(a[3]), text(a[4])};
    }
    for (const Json& one : list(at(saved, "ran_out"))) kept.ran_out.insert(whole(one));
    kept.next = whole(at(saved, "next"));
    kept.frames = static_cast<std::uint32_t>(whole(at(saved, "frames"), audio::kRate));
    if (const Json* p = saved.find("paused")) kept.paused = flag(*p);
    good = good && kept.next > last;
    if (!good) return fail(ErrorCode::invalid_value, "the saved sounds are not as written", "audio");
    for (const std::string& path : sounds().restore(std::move(kept))) warnings.push_back("the sound " + path + " cannot be had: not playing");
    return {};
}

namespace {

Json triple(Vec3 v) { return Json(Json::Array{v.x, v.y, v.z}); }

Result<void> need_run(const Engine::Impl& engine) {
    if (engine.sim.world) return {};
    return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
}

Result<EntityId> entity_of(const Engine::Impl& engine, const Json& args) {
    const auto id = engine.sim.world->resolve(*args.find("entity")->as_string());
    if (!id || !engine.sim.world->alive(*id)) return fail(ErrorCode::not_found, "there is no such entity in the running world", "entity");
    return *id;
}

void name_entity(Json& out, const scene::World* world, EntityId id) {
    if (!id) return;
    out.set("entity", to_string(id));
    if (world)
        if (auto path = world->path(id)) out.set("path", *path);
}

Result<Reply> play_sound(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    const Json& args = call.args;
    audio::Sound sound{.path = *args.find("clip")->as_string()};
    if (const Json* v = args.find("variants")) {
        const Json::Array& more = *v->as_array();
        // By the tick and what sounds already, so that the same ticks choose the same.
        std::uint64_t mixed = (engine.sim.tick + engine.audio->sounds().voices().size() + 1) * 0x9e3779b97f4a7c15ull;
        mixed ^= mixed >> 29;
        const std::size_t pick = static_cast<std::size_t>((mixed >> 32) % (more.size() + 1));
        if (pick > 0) sound.path = *more[pick - 1].as_string();
    }
    const auto number = [&](std::string_view key, float& into) {
        if (const Json* v = args.find(key)) into = static_cast<float>(*v->as_number());
    };
    number("volume", sound.volume);
    number("pitch", sound.pitch);
    number("min_distance", sound.min_distance);
    number("max_distance", sound.max_distance);
    if (const Json* v = args.find("loop")) sound.loop = *v->as_bool();
    if (const Json* v = args.find("while_paused")) sound.while_paused = *v->as_bool();
    EntityId entity{};
    std::optional<Vec3> position;
    if (args.find("entity")) {
        if (args.find("position")) return fail(ErrorCode::invalid_value, "either a position or an entity", "position");
        auto id = entity_of(engine, args);
        if (!id) return fail(std::move(id.error()));
        entity = *id;
    }
    if (const Json* p = args.find("position")) {
        const Json::Array& a = *p->as_array();
        position = Vec3{static_cast<float>(*a[0].as_number()), static_cast<float>(*a[1].as_number()), static_cast<float>(*a[2].as_number())};
    }
    sound.spatial = static_cast<bool>(entity) || position;
    const Json* keep = args.find("keep");
    const bool kept = keep && *keep->as_bool();
    if (kept && sound.spatial) return fail(ErrorCode::invalid_value, "a kept sound has no place: neither position nor entity", "keep");
    audio::Sounds& sounds = engine.audio->sounds();
    if (const audio::Voice* v = kept ? engine.audio->kept(sound.path) : nullptr) {
        Reply reply;
        reply.result.set("voice", v->id).set("seconds", v->clip->seconds() / static_cast<double>(v->sound.pitch)).set("clip", sound.path);
        return reply;
    }
    if (sounds.voices().size() >= kMaxVoices) return fail(ErrorCode::limit_exceeded, "4096 sounds are under way; audio.stop ends them");
    const auto voice = sounds.play(sound, entity, position);
    if (!voice) {
        Errors errors = voice.error();
        errors.front().path = "clip";
        return fail(std::move(errors));
    }
    if (kept) engine.audio->keep(*voice);
    Reply reply;
    const double seconds = sounds.voices().back().clip->seconds() / static_cast<double>(sound.pitch);
    const std::string clip = sound.path;
    sounds.limit(engine.audio->most_sounds(), *engine.sim.world, audio::listener_of(*engine.sim.world));
    reply.result.set("voice", *voice).set("seconds", seconds).set("clip", clip);
    return reply;
}

Result<Reply> audio_volume(Call& call) {
    Engine::Impl& engine = call.engine;
    if (!engine.sim.world) return fail({.code = ErrorCode::invalid_value, .message = "simulation is stopped", .hint = "sim.play or sim.step starts a run"});
    engine.audio->set_master(static_cast<float>(*call.args.find("volume")->as_number()));
    Reply reply;
    reply.result.set("master_volume", engine.audio->master());
    return reply;
}

Result<Reply> stop_sound(Call& call) {
    Engine::Impl& engine = call.engine;
    AETHER_CHECK(need_run(engine));
    std::optional<std::uint64_t> voice;
    if (const Json* v = call.args.find("voice")) voice = static_cast<std::uint64_t>(*v->as_number());
    EntityId entity{};
    if (call.args.find("entity")) {
        if (voice) return fail(ErrorCode::invalid_value, "either a voice or an entity", "voice");
        auto id = entity_of(engine, call.args);
        if (!id) return fail(std::move(id.error()));
        entity = *id;
    }
    Reply reply;
    if (const Json* k = call.args.find("kept"); k && *k->as_bool()) {
        if (voice || entity) return fail(ErrorCode::invalid_value, "kept stands alone: neither voice nor entity", "kept");
        reply.result.set("stopped", engine.audio->stop_kept());
        return reply;
    }
    reply.result.set("stopped", engine.audio->sounds().stop(voice, entity));
    return reply;
}

Result<Reply> audio_state(Call& call) {
    Engine::Impl& engine = call.engine;
    const scene::World* running = engine.sim.world ? &*engine.sim.world : nullptr;
    const scene::World& world = running ? *running : engine.authored;
    const audio::Listener listener = engine.audio->heard(world);
    Json who = Json::make_object();
    who.set("which", "scene").set("position", triple(listener.position));
    name_entity(who, &world, listener.entity);

    struct Row {
        float loudness;
        const audio::Voice* voice;
        audio::Heard heard;
    };
    std::vector<Row> rows;
    Json::Array problems;
    const audio::Sounds* sounds = engine.audio->present();
    if (sounds && running) {
        for (const audio::Voice& v : sounds->voices()) {
            const audio::Heard heard = audio::Sounds::hear(v, *running, listener);
            rows.push_back({std::max(heard.ears.left, heard.ears.right), &v, heard});
        }
        for (const audio::Problem& p : sounds->problems()) {
            Json out = Json::make_object();
            out.set("clip", p.clip).set("message", p.message);
            name_entity(out, running, p.entity);
            problems.push_back(std::move(out));
        }
    }
    std::ranges::stable_sort(rows, std::greater{}, &Row::loudness);
    Json::Array voices;
    for (std::size_t i = 0; i < std::min(rows.size(), engine.options.max_page); ++i) {
        const Row& row = rows[i];
        const audio::Voice& v = *row.voice;
        Json out = Json::make_object();
        out.set("voice", v.id).set("clip", v.sound.path).set("loop", v.sound.loop);
        out.set("at_s", static_cast<double>(v.at) / 4294967296.0 / v.clip->rate).set("length_s", v.clip->seconds());
        out.set("left", row.heard.ears.left).set("right", row.heard.ears.right).set("mixed", i < audio::kVoices && row.loudness > 0);
        if (row.heard.distance) out.set("distance", *row.heard.distance);
        name_entity(out, running, v.entity);
        voices.push_back(std::move(out));
    }
    Reply reply;
    reply.result.set("tick", engine.sim.tick).set("paused", engine.sim.state != Simulation::State::playing).set("device", engine.audio->has_device());
    reply.result.set("listener", std::move(who)).set("master_volume", engine.audio->master());
    reply.result.set("voices", Json(std::move(voices))).set("total", rows.size()).set("problems", Json(std::move(problems)));
    return reply;
}

std::string wav_of(const std::vector<std::int16_t>& samples) {
    std::string out = "RIFF";
    const auto put = [&](std::uint32_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) out += static_cast<char>((value >> (8 * i)) & 0xFF);
    };
    const auto size = static_cast<std::uint32_t>(samples.size() * 2);
    put(36 + size, 4);
    out += "WAVEfmt ";
    put(16, 4), put(1, 2), put(2, 2), put(audio::kRate, 4), put(audio::kRate * 4, 4), put(4, 2), put(16, 2);
    out += "data";
    put(size, 4);
    for (const std::int16_t s : samples) put(static_cast<std::uint16_t>(s), 2);
    return out;
}

Result<Reply> capture_audio(Call& call) {
    Engine::Impl& engine = call.engine;
    const double seconds = *call.args.find("seconds")->as_number();
    const auto ticks = static_cast<std::uint64_t>(std::max(1.0, std::round(seconds * engine.options.tick_hz)));
    std::string name = call.args.find("name") ? *call.args.find("name")->as_string() : std::string();
    if (!std::ranges::all_of(name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'; }))
        return fail(ErrorCode::invalid_value, "a name has only letters, digits, - and _", "name");
    if (name.empty())
        name = std::format("{:%Y%m%d-%H%M%S}-audio-{}", std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::system_clock::now()), engine.audio->next_capture());
    const auto directory = platform::resolve_within(engine.options.project, ".aether/captures");
    if (!directory) return fail(directory.error());
    std::error_code error;
    fs::create_directories(*directory, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot create " + directory->string() + ": " + error.message());

    if (engine.sim.state == Simulation::State::stopped) fork_running(engine);
    engine.sim.state = Simulation::State::paused;
    AudioSystem& system = *engine.audio;
    system.follow();  // a device falls silent before the ticks run by
    system.sounds();
    // A mixer of its own, so that the same ticks give the same file, whatever a device has played.
    const auto mixer = std::make_unique<audio::Mixer>(system.master());
    Direct direct(*mixer);
    audio::Feed feed;

    struct Heard {
        Json entry = Json::make_object();
        std::uint64_t from = 0, to = 0, loudest_at = 0, nearest_at = 0;
        float loudest = -1, left = 0, right = 0, nearest = 0;
        bool placed = false;
    };
    std::map<std::uint64_t, Heard> heard;
    std::vector<std::int16_t> samples;
    Json::Array rms_left, rms_right;
    std::array<double, 2> sum{};
    std::size_t in_block = 0, clipped = 0;
    float peak = 0;
    std::uint64_t frames = 0;
    std::vector<float> buffer;
    const auto close_block = [&] {
        rms_left.push_back(Json(std::sqrt(sum[0] / static_cast<double>(in_block))));
        rms_right.push_back(Json(std::sqrt(sum[1] / static_cast<double>(in_block))));
        sum = {}, in_block = 0;
    };
    for (std::uint64_t t = 0; t < ticks; ++t) {
        if (auto live = call.checkpoint(); !live) {
            Errors errors = std::move(live.error());
            errors.front().message = std::format("stopped after {} of {} ticks, which stay run", t, ticks);
            return fail(std::move(errors));
        }
        engine.run_tick();
        const std::uint32_t n = frames_of(engine.sim.tick, 1.0 / engine.options.tick_hz);
        const scene::World& world = *engine.sim.world;
        const audio::Listener listener = engine.audio->heard(world);
        const audio::Sounds& sounds = *system.present();
        feed.follow(sounds, world, listener, direct, n);
        buffer.resize(2 * std::size_t{n});
        mixer->render(buffer.data(), n);
        mixer->forget_released(mixer->released().size());

        for (const audio::Voice& v : sounds.voices()) {
            if (!feed.serial_of(v.id)) continue;
            const audio::Heard now = audio::Sounds::hear(v, world, listener);
            const auto [it, first] = heard.try_emplace(v.id);
            Heard& h = it->second;
            if (first) {
                h.entry.set("voice", v.id).set("clip", v.sound.path);
                name_entity(h.entry, &world, v.entity);
                h.from = frames;
            }
            h.to = frames + n;
            if (const float loud = std::max(now.ears.left, now.ears.right); loud > h.loudest) h.loudest = loud, h.loudest_at = frames, h.left = now.ears.left, h.right = now.ears.right;
            if (now.distance && (!h.placed || *now.distance < h.nearest)) h.placed = true, h.nearest = *now.distance, h.nearest_at = frames;
        }
        for (std::size_t f = 0; f < n; ++f) {
            for (std::size_t c = 0; c < 2; ++c) {
                const float value = buffer[2 * f + c];
                peak = std::max(peak, std::abs(value));
                sum[c] += static_cast<double>(value) * static_cast<double>(value);
                const auto sample = static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0f, 1.0f) * 32767.0f));
                if (sample >= 32767 || sample <= -32767) ++clipped;
                samples.push_back(sample);
            }
            if (++in_block == kBlock) close_block();
        }
        frames += n;
    }
    if (in_block) close_block();

    const auto file = *directory / (name + ".wav");
    AETHER_CHECK(platform::write_file_atomic(file, wav_of(samples)));
    const auto time = [](std::uint64_t at) { return static_cast<double>(at) / audio::kRate; };
    Json::Array list;
    for (auto& [voice, h] : heard) {
        if (list.size() == engine.options.max_page) break;
        h.entry.set("from_s", time(h.from)).set("to_s", time(h.to)).set("loudest", h.loudest).set("loudest_at_s", time(h.loudest_at));
        h.entry.set("left", h.left).set("right", h.right);
        if (h.placed) h.entry.set("nearest_m", h.nearest).set("nearest_at_s", time(h.nearest_at));
        list.push_back(std::move(h.entry));
    }
    Reply reply;
    reply.result.set("path", file.string()).set("ticks", ticks).set("seconds", time(frames)).set("state", "paused");
    reply.result.set("note", "the simulation has run these ticks and is paused now; sim.play goes on");
    reply.result.set("peak", peak).set("peak_before_limiter", mixer->peak_before_limiter());
    reply.result.set("limited_samples", mixer->limited_frames()).set("clipped_samples", clipped);
    reply.result.set("rms", Json(Json::Object{{"step_s", 0.1}, {"left", Json(std::move(rms_left))}, {"right", Json(std::move(rms_right))}}));
    reply.result.set("heard", Json(std::move(list))).set("heard_total", heard.size());
    for (const audio::Problem& p : system.present()->problems())
        reply.warnings.push_back(Json(Json::Object{{"code", "audio_problem"}, {"message", p.clip + ": " + p.message}}));
    return reply;
}

}  // namespace

bool sounds_playing(const Engine::Impl& engine) { return engine.audio && engine.audio->playing(); }
Json save_audio(Engine::Impl& engine) { return engine.audio->save(); }
Result<void> load_audio(Engine::Impl& engine, const Json& saved, std::vector<std::string>& warnings) { return engine.audio->load(saved, warnings); }

std::function<void(std::chrono::steady_clock::time_point, double, bool, std::vector<std::int16_t>&)> audio_tap(Engine::Impl& engine) {
    auto tap = std::make_shared<Tap>();
    engine.audio->set_tap(tap);
    return [tap](std::chrono::steady_clock::time_point origin, double until, bool last, std::vector<std::int16_t>& out) { tap->take(origin, until, last, out); };
}

void add_audio(Engine::Impl& engine) {
    auto system = std::make_unique<AudioSystem>(engine);
    engine.audio = system.get();
    engine.systems.push_back(std::move(system));
}
void audio_follow(Engine::Impl& engine) { engine.audio->follow(); }
bool audio_outdated(const Engine::Impl& engine) { return engine.audio->outdated(); }

Result<void> Engine::open_audio_device(bool silent) { return impl_->audio->open_device(silent); }

void register_audio_commands(Registry& registry) {
    using namespace shape;
    const auto three = [](std::string doc) { return array(number(""), std::move(doc), 3, 3); };
    registry.add({.name = "audio.play", .game = true,
                  .doc = "Play a clip once (or looped) in the running world, from the next tick: at a position, following an entity, or without a place, then the same in both ears. "
                         "Of the sounds played so (not those of an AudioSource) at most audio.json's max_sounds (64) are kept: the quietest goes first.",
                  .kind = CommandKind::mutation,
                  .args = object({{"clip", string("Project path of a wav, mp3, flac or ogg file, or a built-in clip: asset:step, asset:hit, asset:door, asset:coin, asset:click, asset:whoosh, asset:explosion, asset:fire (for a loop)"), true}, {"variants", array(string(""), "Other clips of which one may be played instead, any as likely as `clip`", 0, 16)},
                                  {"position", three("World space, m")}, {"entity", string("ID or /path to follow")},
                                  {"keep", boolean("Music: goes on through game.load_level. Asked for again while it plays, it is not started a second time: the voice that plays is returned. Only without a place")},
                                  {"volume", number("Default 1", 0, 4)}, {"pitch", number("Also the speed; default 1", 0.25, 4)}, {"loop", boolean("")},
                                  {"while_paused", boolean("Goes on while game.pause holds the game. Default: false, but true when a script that says always: true plays it")},
                                  {"min_distance", number("m; default 1", 0.01, 1e5)}, {"max_distance", number("m; default 50", 0.01, 1e5)}}),
                  .result = object({{"voice", integer("For audio.stop")}, {"seconds", number("Length at this pitch")}, {"clip", string("The one that plays")}}),
                  .permission = "sim.control", .handler = &play_sound});
    registry.add({.name = "audio.stop", .game = true,
                  .doc = "Stop one voice, those of an entity, the kept ones, or with none of the three all. An AudioSource stays silent until its restart or clip changes.",
                  .kind = CommandKind::mutation,
                  .args = object({{"voice", integer("From audio.play or audio.state", 1)}, {"entity", string("ID or /path")}, {"kept", boolean("Every sound that audio.play was told to keep: the music of the level before")}}),
                  .result = object({{"stopped", integer("Voices")}}),
                  .permission = "sim.control", .handler = &stop_sound});
    registry.add({.name = "audio.volume", .game = true,
                  .doc = "How loud everything is in this run: what a volume slider sets. A run that starts again has audio.json's master_volume.",
                  .kind = CommandKind::mutation,
                  .args = object({{"volume", number("0 to 4; 1 is as made", 0, 4), true}}),
                  .result = object({{"master_volume", number("")}}),
                  .permission = "sim.control", .handler = &audio_volume});
    registry.add({.name = "audio.state",
                  .doc = "What sounds in the running world, loudest first, as the scene's listener hears it (the AudioListener; without one on the camera's view axis, as deep as the CharacterController nearest to it; not a flown window view).",
                  .kind = CommandKind::query,
                  .result = object({{"tick", integer("")}, {"paused", boolean("")}, {"device", boolean("Whether this engine plays through a device")},
                                    {"listener", object({{"which", string("scene: the numbers are for the scene's listener")}, {"entity", string("")}, {"path", string("")}, {"position", three("")}})},
                                    {"master_volume", number("From audio.json, not counted into left and right")},
                                    {"voices", array(object({{"voice", integer("")}, {"entity", string("")}, {"path", string("")}, {"clip", string("")}, {"at_s", number("Into the clip")},
                                                             {"length_s", number("")}, {"loop", boolean("")}, {"distance", number("m")}, {"left", number("Gain at the left ear, with volume")},
                                                             {"right", number("")}, {"mixed", boolean("false: silent or one voice too many; it keeps its place")}}), "")},
                                    {"total", integer("Voices; more than listed above the page limit")},
                                    {"problems", array(object({{"entity", string("")}, {"path", string("")}, {"clip", string("")}, {"message", string("")}}), "")}}),
                  .handler = &audio_state});
    registry.add({.name = "audio.capture",
                  .doc = "Run the simulation this far (from stopped: a new run), write what the scene's listener hears to <project>/.aether/captures/<name>.wav "
                         "(16-bit stereo, 48 kHz) and measure it. Needs no device, is faster than real time, and the same ticks give the same file. Leaves the simulation paused.",
                  .kind = CommandKind::mutation,
                  .args = object({{"seconds", number("Of the simulation", 0.01, kMaxCaptureSeconds), true}, {"name", string("Letters, digits, - and _; default the time", 100)}}),
                  .result = object({{"path", string("The wav file")}, {"ticks", integer("")}, {"seconds", number("")}, {"state", string("paused")}, {"note", string("")},
                                    {"peak", number("Largest sample, 1 is full scale")}, {"peak_before_limiter", number("Above 0.98 the limiter turned it down")},
                                    {"limited_samples", integer("Stereo samples turned down")}, {"clipped_samples", integer("At full scale in the file")},
                                    {"rms", object({{"step_s", number("")}, {"left", array(number(""), "")}, {"right", array(number(""), "")}})},
                                    {"heard", array(object({{"voice", integer("")}, {"entity", string("")}, {"path", string("")}, {"clip", string("")}, {"from_s", number("")},
                                                            {"to_s", number("")}, {"loudest", number("Gain at the nearer ear")}, {"loudest_at_s", number("")},
                                                            {"left", number("Gains when loudest")}, {"right", number("")}, {"nearest_m", number("")}, {"nearest_at_s", number("")}}), "")},
                                    {"heard_total", integer("")}}),
                  .permission = "sim.control", .handler = &capture_audio});
}

}  // namespace aether::nexus
