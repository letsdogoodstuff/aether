#pragma once

// The scene as it changes, handed from the engine's thread to whoever shows it.

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

#include "aether/render/renderer.h"

namespace aether::ui { struct Picture; }

namespace aether::render {

class LiveScene {
public:
    struct View {
        std::shared_ptr<const RenderScene> scene;  // the same object while nothing changes
        Settings settings;
        // While a simulation runs: when the scene's tick was published and how long a tick is, so that pictures in
        // between show what moved on its way (between() in render_scene.h). 0: show the scene as it is.
        std::chrono::steady_clock::time_point since{};
        double step = 0;
        std::shared_ptr<const ui::Picture> ui{};  // over the scene; the same object while it looks the same
        bool waiting = false;  // for the next scene, whose assets are being read: `scene` is still the one before
    };
    View get() const {
        const std::lock_guard guard(mutex_);
        return view_;
    }
    void set(View view) {
        std::function<void()> tell;
        {
            const std::lock_guard guard(mutex_);
            view_ = std::move(view);
            tell = changed_;
        }
        if (tell) tell();
    }
    // Called on the engine's thread after each change. Must be quick and thread-safe.
    void on_change(std::function<void()> f) {
        const std::lock_guard guard(mutex_);
        changed_ = std::move(f);
    }

    // Snapshots are made only while somebody holds one of these.
    static std::shared_ptr<void> watch(const std::shared_ptr<LiveScene>& scene) {
        ++scene->watchers_;
        return {nullptr, [scene](void*) { --scene->watchers_; }};
    }
    bool watched() const { return watchers_ > 0; }

private:
    mutable std::mutex mutex_;
    View view_;
    std::function<void()> changed_;
    std::atomic<int> watchers_ = 0;
};

}  // namespace aether::render
