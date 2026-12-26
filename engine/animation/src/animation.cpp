#include "aether/animation/animation.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <unordered_map>

#include "aether/assets/scene.h"
#include "aether/assets/types.h"
#include "ozz/animation/offline/animation_builder.h"
#include "ozz/animation/offline/raw_animation.h"
#include "ozz/animation/offline/raw_skeleton.h"
#include "ozz/animation/offline/skeleton_builder.h"
#include "ozz/animation/runtime/animation.h"
#include "ozz/animation/runtime/blending_job.h"
#include "ozz/animation/runtime/local_to_model_job.h"
#include "ozz/animation/runtime/sampling_job.h"
#include "ozz/animation/runtime/skeleton.h"
#include "ozz/base/maths/simd_math.h"
#include "ozz/base/maths/soa_transform.h"

namespace aether::animation {
namespace {

using ozz::animation::offline::RawAnimation;
using ozz::animation::offline::RawSkeleton;
using ozz::math::Float3;
using ozz::math::Quaternion;

Float3 float3(const Vec3& v) { return {v.x, v.y, v.z}; }
Quaternion quaternion(const Quat& q) {
    const float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return l > 0 ? Quaternion{q.x / l, q.y / l, q.z / l, q.w / l} : Quaternion::identity();
}

}  // namespace

struct Rig::Impl {
    ozz::unique_ptr<ozz::animation::Skeleton> skeleton;
    std::vector<std::uint32_t> node_of;            // by joint
    std::vector<std::uint32_t> joint_of;           // by node, or kNone
    std::vector<std::string> names;                // by joint
    std::vector<scene::Transform> local;           // the rest pose, by joint
    std::unordered_map<std::string_view, std::uint32_t> by_name;
    std::vector<Mat4> rest;
    std::vector<Skin> skins;
    static constexpr std::uint32_t kNone = ~0u;
};

Rig::Rig(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Rig::~Rig() = default;
std::size_t Rig::size() const { return impl_->names.size(); }
std::string_view Rig::name(std::size_t joint) const { return impl_->names[joint]; }
std::optional<std::uint32_t> Rig::find(std::string_view name) const {
    const auto it = impl_->by_name.find(name);
    return it == impl_->by_name.end() ? std::nullopt : std::optional(it->second);
}
std::optional<std::uint32_t> Rig::of_node(std::size_t node) const {
    if (node >= impl_->joint_of.size() || impl_->joint_of[node] == Impl::kNone) return std::nullopt;
    return impl_->joint_of[node];
}
std::span<const Mat4> Rig::rest() const { return impl_->rest; }
const std::vector<Rig::Skin>& Rig::skins() const { return impl_->skins; }
bool Rig::same_as(const Rig& other) const {
    const Impl &a = *impl_, &b = *other.impl_;
    return a.node_of == b.node_of && a.joint_of == b.joint_of && a.names == b.names && a.local == b.local && a.rest == b.rest &&
           std::ranges::equal(a.skins, b.skins, [](const Skin& x, const Skin& y) { return x.joints == y.joints && x.inverse_bind == y.inverse_bind; });
}

Result<std::shared_ptr<const Rig>> Rig::create(const assets::Model& model) {
    std::vector<bool> wanted = assets::moves(model);
    // Parents come before children, so one pass from the end finds everything above.
    for (std::size_t n = model.nodes.size(); n-- > 0;)
        if (wanted[n] && model.nodes[n].parent >= 0) wanted[static_cast<std::size_t>(model.nodes[n].parent)] = true;
    const auto count = static_cast<std::size_t>(std::ranges::count(wanted, true));
    if (count == 0) return fail(ErrorCode::not_found, "the model has neither joints nor clips");
    if (count > kMaxJoints) return fail(ErrorCode::limit_exceeded, std::format("the model has {} joints; {} are supported", count, kMaxJoints));

    // Each joint is named by its node's number, to find them again in the order that the library gives them.
    std::vector<std::vector<std::size_t>> children(model.nodes.size());
    std::vector<std::size_t> roots;
    for (std::size_t n = 0; n < model.nodes.size(); ++n) {
        if (!wanted[n]) continue;
        if (model.nodes[n].parent < 0) roots.push_back(n);
        else children[static_cast<std::size_t>(model.nodes[n].parent)].push_back(n);
    }
    RawSkeleton raw;
    const auto add = [&](const auto& self, const std::vector<std::size_t>& nodes, RawSkeleton::Joint::Children& out) -> void {
        out.resize(nodes.size());
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            const scene::Transform& t = model.nodes[nodes[i]].local;
            const std::string number = std::to_string(nodes[i]);
            out[i].name.assign(number.data(), number.size());
            out[i].transform = {float3(t.position), quaternion(t.rotation), float3(t.scale)};
            self(self, children[nodes[i]], out[i].children);
        }
    };
    add(add, roots, raw.roots);

    auto impl = std::make_unique<Impl>();
    impl->skeleton = ozz::animation::offline::SkeletonBuilder()(raw);
    if (!impl->skeleton) return fail(ErrorCode::internal, "the joints could not be prepared");
    const std::vector<std::string> keys = assets::node_keys(model);
    impl->joint_of.assign(model.nodes.size(), Impl::kNone);
    for (const char* number : impl->skeleton->joint_names()) {
        const auto node = static_cast<std::uint32_t>(std::stoul(number));
        impl->joint_of[node] = static_cast<std::uint32_t>(impl->node_of.size());
        impl->node_of.push_back(node);
        impl->names.push_back(keys[node]);
        impl->local.push_back(model.nodes[node].local);
        const scene::Transform& t = model.nodes[node].local;
        const Mat4 local = compose(t.position, t.rotation, t.scale);
        const std::int32_t parent = model.nodes[node].parent;
        impl->rest.push_back(parent < 0 ? local : impl->rest[impl->joint_of[static_cast<std::size_t>(parent)]] * local);
    }
    for (std::uint32_t j = 0; j < impl->names.size(); ++j) impl->by_name.emplace(impl->names[j], j);
    for (const assets::SkinData& s : model.skins) {
        Skin& skin = impl->skins.emplace_back();
        for (const std::uint32_t node : s.joints) skin.joints.push_back(impl->joint_of[node]);
        skin.inverse_bind = s.inverse_bind;
    }
    return std::shared_ptr<const Rig>(new Rig(std::move(impl)));
}

// ---- clips

struct Clip::Impl {
    std::string name;
    float seconds = 0;
    std::size_t lost = 0;
    ozz::unique_ptr<ozz::animation::Animation> animation;
};
Clip::Clip(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Clip::~Clip() = default;
const std::string& Clip::name() const { return impl_->name; }
float Clip::seconds() const { return impl_->seconds; }
std::size_t Clip::lost_joints() const { return impl_->lost; }

namespace {

// Longest piece of a curve that is replaced by a straight one, in seconds.
constexpr float kCurveStep = 1.0f / 60;

Float3 value(const float* v, Float3*) { return {v[0], v[1], v[2]}; }
Quaternion value(const float* v, Quaternion*) { return quaternion({v[0], v[1], v[2], v[3]}); }

// The keys a clip may come to, over all its joints: 4 million take some 80 MB.
constexpr std::size_t kMostClipKeys = 4'000'000;

// The keys of one channel in the library's form, which knows straight lines only. Times are made to start at `start`.
template <class Key>
void convert(const assets::AnimationChannel& c, float start, ozz::vector<Key>& out) {
    using Value = typename Key::Value;
    constexpr std::size_t n = std::is_same_v<Value, Quaternion> ? 4 : 3;
    const bool cubic = c.interpolation == assets::Interpolation::cubic;
    const std::size_t stride = cubic ? n * 3 : n, middle = cubic ? n : 0;
    const auto push_at = [&](float time, const float* v) {  // counted from `start`
        if (!out.empty() && time <= out.back().time) return;  // keys must ascend; the first of equal ones stays
        out.push_back({time, value(v, static_cast<Value*>(nullptr))});
    };
    const auto push = [&](float time, const float* v) { push_at(std::max(time - start, 0.0f), v); };
    for (std::size_t k = 0; k < c.times.size(); ++k) {
        const float* at = &c.values[k * stride];
        push(c.times[k], at + middle);
        if (k + 1 == c.times.size()) break;
        const float begin = c.times[k], length = c.times[k + 1] - begin;
        if (!(length > 0)) continue;
        if (c.interpolation == assets::Interpolation::step) {
            // Holds until just before the next key: the last time below it, which adding `start` would round away again.
            push_at(std::nextafter(c.times[k + 1] - start, 0.0f), at + middle);
        } else if (cubic) {
            const float *next = &c.values[(k + 1) * stride], *p0 = at + n, *m0 = at + n * 2, *m1 = next, *p1 = next + n;
            const int pieces = std::clamp(static_cast<int>(std::ceil(length / kCurveStep)), 1, 1000);
            for (int i = 1; i < pieces; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(pieces), t2 = t * t, t3 = t2 * t;
                std::array<float, 4> v{};
                for (std::size_t a = 0; a < n; ++a)
                    v[a] = (2 * t3 - 3 * t2 + 1) * p0[a] + length * (t3 - 2 * t2 + t) * m0[a] + (3 * t2 - 2 * t3) * p1[a] + length * (t3 - t2) * m1[a];
                push(begin + length * t, v.data());
            }
        }
    }
}

// Whether a channel says the same all the time, so that it only repeats the rest pose of its file.
bool constant(const assets::AnimationChannel& c, std::size_t width) {
    const bool cubic = c.interpolation == assets::Interpolation::cubic;
    const std::size_t stride = cubic ? width * 3 : width, middle = cubic ? width : 0;
    for (std::size_t k = 1; k < c.times.size(); ++k)
        for (std::size_t a = 0; a < width; ++a)
            if (std::fabs(c.values[k * stride + middle + a] - c.values[middle + a]) > 1e-5f) return false;
    return true;
}

}  // namespace

Result<std::shared_ptr<const Clip>> Clip::create(const Rig& rig, const assets::Model& from, std::size_t index) {
    if (index >= from.animations.size()) return fail(ErrorCode::not_found, "there is no such clip");
    const assets::AnimationData& in = from.animations[index];
    const Rig::Impl& r = rig.impl();
    const std::vector<std::string> keys = assets::node_keys(from);
    // The rig's own model, as far as it matters: then nodes are the same by number.
    const bool own = [&] {
        for (std::size_t j = 0; j < r.names.size(); ++j)
            if (r.node_of[j] >= keys.size() || keys[r.node_of[j]] != r.names[j] || !(from.nodes[r.node_of[j]].local == r.local[j])) return false;
        return true;
    }();

    float start = std::numeric_limits<float>::max(), end = 0;
    std::vector<bool> lost(from.nodes.size());
    struct Used { const assets::AnimationChannel* channel; std::uint32_t joint; };
    std::vector<Used> used;
    for (const assets::AnimationChannel& c : in.channels) {
        if (c.path == assets::ChannelPath::weights || c.times.empty() || c.node >= from.nodes.size()) continue;
        if (!std::ranges::all_of(c.times, [](float t) { return std::isfinite(t); }) || !std::ranges::all_of(c.values, [](float v) { return std::isfinite(v); }))
            return fail(ErrorCode::invalid_value, std::format("clip '{}' has keys that are no numbers", in.name));
        const auto joint = own ? rig.of_node(c.node) : rig.find(keys[c.node]);
        start = std::min(start, c.times.front());
        end = std::max(end, c.times.back());
        if (joint) used.push_back({&c, *joint});
        else lost[c.node] = true;
    }
    if (used.empty()) return fail(ErrorCode::not_found, std::format("clip '{}' moves no joint of this figure", in.name));

    // A curve becomes many keys, so a small file can ask for billions of them.
    std::size_t keys_needed = 0;
    for (const Used& u : used) {
        const std::vector<float>::size_type n = u.channel->times.size();
        keys_needed += n * 2;
        if (u.channel->interpolation == assets::Interpolation::cubic)
            for (std::size_t k = 0; k + 1 < n; ++k)
                keys_needed += static_cast<std::size_t>(std::clamp(std::ceil((u.channel->times[k + 1] - u.channel->times[k]) / kCurveStep), 0.0f, 1000.0f));
        if (keys_needed > kMostClipKeys)
            return fail(ErrorCode::limit_exceeded, std::format("clip '{}' has more than {} keys", in.name, kMostClipKeys));
    }

    RawAnimation raw;
    const float seconds = std::max(end - start, 0.0f);
    raw.duration = std::max(seconds, 1.0f / 60);  // the library knows no clips without length
    raw.tracks.resize(r.names.size());
    for (const Used& u : used) {
        RawAnimation::JointTrack& track = raw.tracks[u.joint];
        if (u.channel->path == assets::ChannelPath::translation) {
            if (!own && constant(*u.channel, 3)) continue;  // the other figure's proportions
            track.translations.clear();
            convert(*u.channel, start, track.translations);
        } else if (u.channel->path == assets::ChannelPath::rotation) {
            track.rotations.clear();
            convert(*u.channel, start, track.rotations);
        } else {
            track.scales.clear();
            convert(*u.channel, start, track.scales);
        }
    }
    for (std::size_t j = 0; j < raw.tracks.size(); ++j) {
        const scene::Transform& t = r.local[j];
        RawAnimation::JointTrack& track = raw.tracks[j];
        if (track.translations.empty()) track.translations.push_back({0, float3(t.position)});
        if (track.rotations.empty()) track.rotations.push_back({0, quaternion(t.rotation)});
        if (track.scales.empty()) track.scales.push_back({0, float3(t.scale)});
    }
    auto impl = std::make_unique<Impl>();
    impl->name = in.name;
    impl->seconds = seconds;
    impl->lost = static_cast<std::size_t>(std::ranges::count(lost, true));
    impl->animation = ozz::animation::offline::AnimationBuilder()(raw);
    if (!impl->animation) return fail(ErrorCode::invalid_value, std::format("clip '{}' could not be prepared", in.name));
    return std::shared_ptr<const Clip>(new Clip(std::move(impl)));
}

// ---- poses

struct Poser::Impl {
    // Where a clip was read last, so that the next reading goes on from there. Keeps the clip, whose address it is known by.
    struct Reading {
        std::shared_ptr<const Clip> clip;
        std::unique_ptr<ozz::animation::SamplingJob::Context> context;
        std::uint64_t used = 0;
    };
    std::vector<Reading> readings;
    std::uint64_t turn = 0;
    std::vector<ozz::vector<ozz::math::SoaTransform>> locals;
    ozz::vector<ozz::math::SoaTransform> blended;
    ozz::vector<ozz::math::Float4x4> models;
    // Only figures with overlays have these.
    std::vector<ozz::vector<ozz::math::SoaTransform>> over;
    std::vector<ozz::vector<ozz::math::SimdFloat4>> masks;
    ozz::vector<ozz::math::SoaTransform> under, reference;

    static constexpr std::size_t kReadings = 16;  // the clip and those being left, and the overlays with theirs
    ozz::animation::SamplingJob::Context& context(const std::shared_ptr<const Clip>& clip, int joints) {
        auto it = std::ranges::find(readings, clip, &Reading::clip);
        if (it == readings.end()) {
            if (readings.size() < kReadings) it = readings.insert(readings.end(), Reading{});
            else it = std::ranges::min_element(readings, {}, &Reading::used);
            it->clip = clip;
            it->context = std::make_unique<ozz::animation::SamplingJob::Context>(joints);
        }
        it->used = ++turn;
        return *it->context;
    }
};

Poser::Poser() : impl_(std::make_unique<Impl>()) {}
Poser::Poser(Poser&&) noexcept = default;
Poser& Poser::operator=(Poser&&) noexcept = default;
Poser::~Poser() = default;

namespace {

// The clip's pose at a time, into `out`.
bool sample(const std::shared_ptr<const Clip>& clip, ozz::animation::SamplingJob::Context& context, double seconds, bool loop,
            ozz::vector<ozz::math::SoaTransform>& out) {
    const Clip::Impl& c = clip->impl();
    const auto length = static_cast<double>(c.seconds);
    double at = 0;
    if (length > 0) {
        at = loop ? std::fmod(seconds, length) : std::clamp(seconds, 0.0, length);
        if (at < 0) at += length;
    }
    ozz::animation::SamplingJob job;
    job.animation = c.animation.get();
    job.context = &context;
    job.ratio = static_cast<float>(at / static_cast<double>(c.animation->duration()));
    job.output = ozz::make_span(out);
    return job.Run();
}

// What `pose` does beyond `from`, as ozz's additive layers apply it.
void difference(ozz::vector<ozz::math::SoaTransform>& pose, const ozz::vector<ozz::math::SoaTransform>& from) {
    using namespace ozz::math;
    const SimdFloat4 zero = simd_float4::zero(), one = simd_float4::one();
    const auto ratio = [&](SimdFloat4 a, SimdFloat4 b) { return Select(CmpNe(b, zero), a / b, one); };
    for (std::size_t i = 0; i < pose.size(); ++i) {
        SoaTransform& p = pose[i];
        const SoaTransform& r = from[i];
        p.translation = p.translation - r.translation;
        // ozz declares its operators outside of its namespaces, where ours hide them.
        p.rotation = ::operator*(Conjugate(r.rotation), p.rotation);
        p.scale = {ratio(p.scale.x, r.scale.x), ratio(p.scale.y, r.scale.y), ratio(p.scale.z, r.scale.z)};
    }
}

}  // namespace

void Poser::pose(const Rig& rig, std::span<const Layer> layers, std::vector<Mat4>& joints, std::span<const Overlay> overlays) {
    Impl& p = *impl_;
    const ozz::animation::Skeleton& skeleton = *rig.impl().skeleton;
    const auto soa = static_cast<std::size_t>(skeleton.num_soa_joints());

    // What each layer still shows below those after it.
    std::vector<ozz::animation::BlendingJob::Layer> blend;
    p.locals.resize(std::max(p.locals.size(), layers.size()));
    float left = 1;
    for (std::size_t i = layers.size(); i-- > 0 && left > 0;) {
        const Layer& l = layers[i];
        const float weight = std::clamp(l.weight, 0.0f, 1.0f) * left;
        left -= weight;
        if (l.weight >= 1) left = 0;
        if (weight <= 0) continue;
        if (!l.clip) {
            blend.push_back({.weight = weight, .transform = skeleton.joint_rest_poses(), .joint_weights = {}});
            continue;
        }
        auto& local = p.locals[i];
        local.resize(soa);
        if (!sample(l.clip, p.context(l.clip, skeleton.num_joints()), l.seconds, l.loop, local)) continue;
        blend.push_back({.weight = weight, .transform = ozz::make_span(local), .joint_weights = {}});
    }
    if (left > 0) blend.push_back({.weight = left, .transform = skeleton.joint_rest_poses(), .joint_weights = {}});

    ozz::span<const ozz::math::SoaTransform> local = blend.front().transform;
    if (blend.size() > 1) {
        p.blended.resize(soa);
        ozz::animation::BlendingJob job;
        job.threshold = 1e-6f;
        job.layers = ozz::make_span(blend);
        job.rest_pose = skeleton.joint_rest_poses();
        job.output = ozz::make_span(p.blended);
        if (job.Run()) local = ozz::make_span(p.blended);
    }
    // One group after another, each on what those before it made.
    const auto count = static_cast<std::size_t>(skeleton.num_joints());
    std::vector<bool> inside(overlays.empty() ? 0 : count);
    std::vector<float> below, mask(overlays.empty() ? 0 : soa * 4), keep;
    for (std::size_t first = 0, end = 0; first < overlays.size(); first = end) {
        while (end < overlays.size() && overlays[end].group == overlays[first].group) ++end;
        const std::size_t n = end - first;
        p.over.resize(std::max(p.over.size(), n));
        p.masks.resize(std::max(p.masks.size(), n));
        keep.assign(soa * 4, 1.0f);
        std::vector<ozz::animation::BlendingJob::Layer> covering, added;
        const auto simd = [soa](const std::vector<float>& in, ozz::vector<ozz::math::SimdFloat4>& out) {
            out.resize(soa);
            for (std::size_t i = 0; i < soa; ++i) out[i] = ozz::math::simd_float4::Load(in[i * 4], in[i * 4 + 1], in[i * 4 + 2], in[i * 4 + 3]);
        };
        for (std::size_t k = 0; k < n; ++k) {
            const Overlay& o = overlays[first + k];
            auto& sampled = p.over[k];
            sampled.resize(soa);
            if (!o.clip || !(o.weight > 0) || !sample(o.clip, p.context(o.clip, skeleton.num_joints()), o.seconds, o.loop, sampled)) continue;
            // Parents come before their children.
            std::ranges::fill(mask, 0.0f);
            for (std::size_t j = 0; j < count; ++j) {
                const auto parent = skeleton.joint_parents()[j];
                inside[j] = o.from == Overlay::kAll || j == o.from || (parent >= 0 && inside[static_cast<std::size_t>(parent)]);
                mask[j] = inside[j] ? 1.0f : 0.0f;
            }
            simd(mask, p.masks[k]);
            const float weight = std::min(o.weight, 1.0f);
            const ozz::animation::BlendingJob::Layer layer{.weight = weight, .transform = ozz::make_span(sampled), .joint_weights = ozz::make_span(p.masks[k])};
            if (o.reference) {
                p.reference.resize(soa);
                if (!sample(o.reference, p.context(o.reference, skeleton.num_joints()), o.reference_seconds, false, p.reference)) continue;
                difference(sampled, p.reference);
                added.push_back(layer);
            } else {
                for (std::size_t j = 0; j < count; ++j) keep[j] = std::max(keep[j] - weight * mask[j], 0.0f);
                covering.push_back(layer);
            }
        }
        if (covering.empty() && added.empty()) continue;
        p.under.assign(local.begin(), local.end());
        ozz::vector<ozz::math::SimdFloat4> rest_of;
        simd(keep, rest_of);
        covering.insert(covering.begin(), {.weight = 1, .transform = ozz::make_span(p.under), .joint_weights = ozz::make_span(rest_of)});
        p.blended.resize(soa);
        ozz::animation::BlendingJob job;
        job.threshold = 1e-6f;
        job.layers = ozz::make_span(covering);
        job.additive_layers = ozz::make_span(added);
        job.rest_pose = skeleton.joint_rest_poses();
        job.output = ozz::make_span(p.blended);
        if (job.Run()) local = ozz::make_span(p.blended);
    }
    p.models.resize(static_cast<std::size_t>(skeleton.num_joints()));
    ozz::animation::LocalToModelJob job;
    job.skeleton = &skeleton;
    job.input = local;
    job.output = ozz::make_span(p.models);
    joints.resize(p.models.size());
    if (!job.Run()) {
        std::ranges::copy(rig.rest(), joints.begin());
        return;
    }
    for (std::size_t j = 0; j < joints.size(); ++j)
        for (std::size_t c = 0; c < 4; ++c) ozz::math::StorePtrU(p.models[j].cols[c], &joints[j].m[c * 4]);
}

}  // namespace aether::animation
