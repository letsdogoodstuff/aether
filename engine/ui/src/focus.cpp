#include <algorithm>
#include <cmath>

#include "aether/ui/ui.h"

namespace aether::ui {
namespace {

bool takes_focus(const Node& n) { return (n.kind == Kind::button || n.kind == Kind::slider || n.kind == Kind::toggle) && !n.disabled && !called(n).empty(); }

bool hidden(const Node& n) {
    const Json* v = n.style.find("display");
    return v && v->as_string() && *v->as_string() == "none";
}
bool any_in(const Node& n) {
    if (hidden(n)) return false;
    return takes_focus(n) || std::ranges::any_of(n.children, any_in);
}
bool any_modal(const Node& n) {
    if (hidden(n)) return false;
    return n.modal || std::ranges::any_of(n.children, any_modal);
}

}  // namespace

std::vector<Target> targets_of(const Picture& picture, float width) {
    static const Fonts kOwn;
    const Fonts& fonts = picture.fonts ? *picture.fonts : kOwn;
    std::vector<Target> out;
    std::size_t modal_from = 0, modal_to = 0;  // of the last modal element, in `out`
    bool modal = false;
    for (std::size_t s = 0; s < picture.screens.size() && s < picture.keys.size(); ++s) {
        if (!picture.screens[s] || (!any_in(*picture.screens[s]) && !picture.screens[s]->modal)) continue;
        const std::vector<Placed> placed = layout(*picture.screens[s], fonts, width, 1080);
        // Which elements are under a modal one, or under one that the pointer goes through.
        std::vector<const Node*> under(placed.size(), nullptr);
        std::vector<bool> through(placed.size(), false);
        const Node* last_modal = nullptr;
        for (std::size_t i = 0; i < placed.size(); ++i) {
            const Node& n = *placed[i].node;
            const Json* events = n.style.find("pointerEvents");
            const std::string* word = events ? events->as_string() : nullptr;
            through[i] = word ? *word == "none" : i != 0 && through[placed[i].parent];
            under[i] = n.modal ? &n : i != 0 ? under[placed[i].parent] : nullptr;
            if (n.modal) last_modal = &n;
        }
        if (last_modal) modal = true, modal_from = out.size();
        for (std::size_t i = 0; i < placed.size(); ++i) {
            const Placed& p = placed[i];
            if (!takes_focus(*p.node) || p.width <= 0 || p.height <= 0 || (last_modal && under[i] != last_modal)) continue;
            out.push_back({picture.keys[s], p.node, p.x, p.y, p.width, p.height, !through[i]});
        }
        if (last_modal) modal_to = out.size();
    }
    if (modal) return {out.begin() + static_cast<std::ptrdiff_t>(modal_from), out.begin() + static_cast<std::ptrdiff_t>(modal_to)};
    return out;
}

std::string_view called(const Node& node) {
    if (!node.name.empty()) return node.name;
    return node.kind == Kind::button ? std::string_view(node.text) : std::string_view();
}

bool is_menu(const Picture& picture) {
    return std::ranges::any_of(picture.screens, [](const auto& root) { return root && (any_modal(*root) || (!root->keeps_game && any_in(*root))); });
}

std::vector<Event> Focus::step(const Picture& picture, const Controls& c) {
    std::vector<Event> out;
    const std::vector<Target> targets = targets_of(picture, c.width);
    // Keys and pads want something to be on; a pointer only what it is on.
    const bool stepped = c.x != 0 || c.y != 0 || c.tab != 0 || c.accept;
    const bool was_pointing = pointing_;
    if (stepped || c.back) pointing_ = false;
    else if (c.pointer && (c.moved || c.pressed)) pointing_ = true;
    if (targets.empty()) {
        clear();
        if (c.back) out.push_back({Event::Kind::back, 0, {}, 0});
        return out;
    }
    const auto find = [&]() -> const Target* {
        for (const Target& t : targets)
            if (t.key == key_ && called(*t.node) == name_) return &t;
        return nullptr;
    };
    const auto take = [&](const Target& t) { key_ = t.key, name_ = std::string(called(*t.node)); };
    const Target* at = find();
    bool given = false;  // by this step: its first key only shows where the focus is
    if (!at) {
        held_ = false;
        key_ = 0, name_.clear();
        const auto first = std::ranges::find_if(targets, [](const Target& t) { return t.node->autofocus; });
        if (first != targets.end() || !pointing_) {
            at = first != targets.end() ? &*first : &targets.front();
            take(*at);
            given = was_pointing && stepped;
        }
    }
    const auto change = [&](const Target& t, double value) {
        out.push_back({Event::Kind::change, t.key, std::string(called(*t.node)), value});
    };
    const auto press = [&](const Target& t) {
        if (t.node->kind == Kind::button) out.push_back({Event::Kind::click, t.key, std::string(called(*t.node)), 0});
        if (t.node->kind == Kind::toggle) change(t, t.node->value == 0 ? 1 : 0);
    };
    // Where the pointer is along a slider, in hundredths of its range.
    const auto slide = [&](const Target& t) {
        const double share = std::clamp(static_cast<double>((c.px - t.x) / t.width), 0.0, 1.0);
        const double value = t.node->min + std::round(share * 100) / 100 * (t.node->max - t.node->min);
        if (value != t.node->value) change(t, value);
    };

    if (c.pointer && (c.moved || c.pressed || c.released)) {
        const Target* over = nullptr;
        for (const Target& t : targets)
            if (t.clickable && t.holds(c.px, c.py)) over = &t;  // the last is in front
        hover_key_ = over ? over->key : 0;
        hover_name_ = over ? std::string(called(*over->node)) : std::string();
        if (held_ && at && at->node->kind == Kind::slider) {
            slide(*at);  // goes on wherever the pointer is
        } else if (over) {
            take(*over);
            at = over;
        }
        if (c.pressed && over) {
            held_ = true;
            if (over->node->kind == Kind::slider) slide(*over);
        }
        if (c.released) {
            if (held_ && over == at && over) press(*over);
            held_ = false;
        }
    }

    if (c.back) out.push_back({Event::Kind::back, key_, {}, 0});
    if (!at || given) return out;
    if (!pointing_) hover_key_ = 0, hover_name_.clear();
    if (c.tab != 0) {
        const auto n = static_cast<std::ptrdiff_t>(targets.size());
        const std::ptrdiff_t next = ((at - targets.data()) + (c.tab > 0 ? 1 : -1) + n) % n;
        at = &targets[static_cast<std::size_t>(next)];
        take(*at), held_ = false;
    }
    if (at->node->kind == Kind::slider && c.x != 0 && c.y == 0) {
        const double value = std::clamp(at->node->value + c.x * (at->node->max - at->node->min) / 10, at->node->min, at->node->max);
        if (value != at->node->value) change(*at, value);
    } else if (c.x != 0 || c.y != 0) {
        // The nearest one that way; what lies to the side counts twice.
        const Target* best = nullptr;
        float least = 0;
        for (const Target& t : targets) {
            const float dx = t.x + t.width / 2 - (at->x + at->width / 2), dy = t.y + t.height / 2 - (at->y + at->height / 2);
            const float along = dx * static_cast<float>(c.x) + dy * static_cast<float>(c.y);
            const float aside = std::abs(dx * static_cast<float>(c.y)) + std::abs(dy * static_cast<float>(c.x));
            if (along <= 0.5f) continue;
            if (const float cost = along + 2 * aside; !best || cost < least) best = &t, least = cost;
        }
        if (best) take(*best), at = best, held_ = false;
    }
    if (c.accept) press(*at);
    return out;
}

}  // namespace aether::ui
