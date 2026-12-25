#include <algorithm>
#include <cmath>

#include "aether/ui/ui.h"

namespace aether::ui {
namespace {

bool takes_focus(const Node& n) {
    return (n.kind == Kind::button || n.kind == Kind::slider || n.kind == Kind::toggle || n.kind == Kind::field) && !n.disabled && !called(n).empty();
}

bool word_is(const Node& n, std::string_view key, std::string_view word) {
    const Json* v = n.style.find(key);
    return v && v->as_string() && *v->as_string() == word;
}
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
        const std::vector<Placed> placed = layout(*picture.screens[s], fonts, width, 1080, &picture.scrolls, picture.keys[s]);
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
            std::string_view font;
            for (std::size_t at = i;; at = placed[at].parent) {
                const Json* named = placed[at].node->style.find("font");
                if (named && named->as_string()) {
                    font = *named->as_string();
                    break;
                }
                if (at == 0) break;
            }
            out.push_back({picture.keys[s], p.node, p.x, p.y, p.width, p.height, !through[i], p.inner_x, p.inner_y, p.inner_width, p.inner_height,
                           p.font_size, std::string(font)});
            Target& t = out.back();
            for (std::size_t at = i; at != 0;) {
                at = placed[at].parent;
                const Placed& a = placed[at];
                if (!a.scrolls && word_is(*a.node, "overflow", "visible")) continue;
                if (!a.scrolls && !a.node->style.find("overflow")) continue;
                t.seen_left = std::max(t.seen_left, a.x), t.seen_top = std::max(t.seen_top, a.y);
                t.seen_right = std::min(t.seen_right, a.x + a.width), t.seen_bottom = std::min(t.seen_bottom, a.y + a.height);
                if (a.scrolls && !t.scroller) t.scroller = a.node, t.view_top = a.y, t.view_height = a.height, t.scrolled = a.offset;
            }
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

void Focus::type_into(std::uint64_t key, const Node& field) {
    if (typing_ && key_ == key && name_ == called(field)) return;
    leave();
    key_ = key, name_ = std::string(called(field)), typing_ = true;
    caret_ = {field.text.size(), field.text.size()};
}

std::optional<Bar> bar_of(const Placed& p) {
    if (!p.scrolls || p.most <= 0 || p.height <= 0) return std::nullopt;
    Bar out{.x = p.x + p.width - 10, .y = p.y, .width = 10, .height = p.height};
    out.thumb_height = std::max(p.height * p.height / (p.height + p.most), std::min(p.height, 24.0f));
    out.thumb_y = p.y + (p.height - out.thumb_height) * p.offset / p.most;
    return out;
}

std::vector<Event> Focus::step(const Picture& picture, const Controls& c) {
    std::vector<Event> out;
    static const Fonts kOwn;
    const Fonts& fonts = picture.fonts ? *picture.fonts : kOwn;
    // The wheel turns the innermost element that scrolls under the pointer, and its bar can be held.
    bool on_bar = false;
    if (!c.pointer || c.released) bar_.reset();
    if (!c.pointer) over_scroll_ = false;
    if (c.pointer && (c.moved || c.wheel != 0 || c.pressed || bar_)) {
        over_scroll_ = false;
        for (std::size_t s = picture.screens.size(); s-- > 0;) {
            if (!picture.screens[s] || s >= picture.keys.size()) continue;
            const std::uint64_t key = picture.keys[s];
            const std::vector<Placed> placed = layout(*picture.screens[s], fonts, c.width, 1080, &scrolls_, key);
            bool done = false;
            for (std::size_t i = placed.size(); i-- > 0 && !done;) {
                const Placed& p = placed[i];
                if (!p.scrolls) continue;
                const auto put = [&](float to) {
                    to = std::clamp(to, 0.0f, p.most);
                    scrolls_[{key, p.node->name}] = p.node->stick_end && to >= p.most ? kAtEnd : to;
                };
                const std::optional<Bar> bar = bar_of(p);
                if (bar_ && bar_->first == key && bar_->second == p.node->name) {
                    if (bar && bar->height > bar->thumb_height) put((c.py - bar_at_ - bar->y) / (bar->height - bar->thumb_height) * p.most);
                    on_bar = done = true;
                } else if (!bar_ && c.px >= p.x && c.px < p.x + p.width && c.py >= p.y && c.py < p.y + p.height) {
                    over_scroll_ = true;
                    if (c.pressed && bar && c.px >= bar->x) {
                        const bool on_thumb = c.py >= bar->thumb_y && c.py < bar->thumb_y + bar->thumb_height;
                        bar_ = {key, p.node->name};
                        bar_at_ = on_thumb ? c.py - bar->thumb_y : bar->thumb_height / 2;
                        if (!on_thumb && bar->height > bar->thumb_height) put((c.py - bar_at_ - bar->y) / (bar->height - bar->thumb_height) * p.most);
                        on_bar = done = true;
                    }
                    if (c.wheel != 0 && p.most > 0) put(p.offset - c.wheel * kWheelStep), done = true;
                }
            }
            if (done) break;
        }
    }
    // While a field has the keyboard, the keys that would move the focus or press are its own.
    const bool was_typing = typing_;
    Picture moved = picture;
    moved.scrolls = scrolls_;
    const std::vector<Target> targets = targets_of(moved, c.width);
    // Keys and pads want something to be on; a pointer only what it is on.
    const bool stepped = !was_typing && (c.x != 0 || c.y != 0 || c.tab != 0 || c.accept);
    const bool was_pointing = pointing_;
    if (stepped || (c.back && !was_typing)) pointing_ = false;
    else if (c.pointer && (c.moved || c.pressed)) pointing_ = true;
    if (targets.empty()) {
        clear();
        if (c.back && !was_typing) out.push_back({Event::Kind::back, 0, {}, 0});
        return out;
    }
    const auto find = [&]() -> const Target* {
        for (const Target& t : targets)
            if (t.key == key_ && called(*t.node) == name_) return &t;
        return nullptr;
    };
    // Keys bring what they go to into view.
    const auto show = [&](const Target& t) {
        if (!t.scroller) return;
        float by = 0;
        if (t.y < t.view_top) by = t.y - t.view_top;
        else if (t.y + t.height > t.view_top + t.view_height) by = std::min(t.y + t.height - t.view_top - t.view_height, t.y - t.view_top);
        if (by != 0) scrolls_[{t.key, t.scroller->name}] = std::max(t.scrolled + by, 0.0f);
    };
    const auto take = [&](const Target& t) {
        if (t.key != key_ || called(*t.node) != name_) leave();
        key_ = t.key, name_ = std::string(called(*t.node));
    };
    // A menu that keys walk through: a field the focus comes to takes what is typed.
    const auto walked_to = [&](const Target& t) {
        if (t.node->kind == Kind::field && is_menu(picture)) type_into(t.key, *t.node);
    };
    const Target* at = find();
    bool given = false;  // by this step: its first key only shows where the focus is
    if (!at) {
        held_ = false;
        leave();
        key_ = 0, name_.clear();
        const auto first = std::ranges::find_if(targets, [](const Target& t) { return t.node->autofocus; });
        if (first != targets.end() || !pointing_) {
            at = first != targets.end() ? &*first : &targets.front();
            take(*at);
            given = was_pointing && stepped;
            if (at->node->autofocus) walked_to(*at);  // a field that was only given the focus waits for Return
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

    // The cursor goes where the pointer is.
    const auto point_at = [&](const Target& t, bool from_here) {
        caret_.cursor = place_at(*t.node, fonts, t.font, t.font_size, t.inner_width, t.inner_height, caret_, c.px - t.inner_x, c.py - t.inner_y);
        if (from_here) caret_.anchor = caret_.cursor;
    };
    if (!on_bar && c.pointer && (c.moved || c.pressed || c.released)) {
        const Target* over = nullptr;
        for (const Target& t : targets)
            if (t.clickable && t.holds(c.px, c.py)) over = &t;  // the last is in front
        hover_key_ = over ? over->key : 0;
        hover_name_ = over ? std::string(called(*over->node)) : std::string();
        if (held_ && at && at->node->kind == Kind::slider) {
            slide(*at);  // goes on wherever the pointer is
        } else if (held_ && typing_ && at && at->node->kind == Kind::field) {
            point_at(*at, false);  // selects
        } else if (over && (!typing_ || c.pressed)) {  // the pointer passing by does not take the keyboard away
            take(*over);
            at = over;
        }
        if (c.pressed && !over) leave();
        if (c.pressed && over && over->node->kind == Kind::field) {
            type_into(over->key, *over->node);
            point_at(*over, true);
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

    if (was_typing || typing_) {
        if (c.back) leave();  // a pad's b, or the key that is among the edits
        composing_ = typing_ ? c.composing : std::string();
    }
    if (typing_ && at && at->node->kind == Kind::field) {
        const Node& field = *at->node;
        std::string text = field.text;
        caret_.cursor = std::min(caret_.cursor, text.size()), caret_.anchor = std::min(caret_.anchor, text.size());
        std::vector<Edit> edits = std::move(pending_);
        edits.insert(edits.end(), c.edits.begin(), c.edits.end());
        pending_.clear();
        bool changed = false;
        const auto say = [&](Event::Kind kind) { out.push_back({.kind = kind, .key = key_, .name = name_, .field = true, .text = text}); };
        const std::string before = clipboard_;
        for (std::size_t i = 0; i < edits.size() && typing_; ++i) {
            const Edited did = edit(field, text, caret_, edits[i], clipboard_);
            if (did == Edited::text) changed = true;
            if (did == Edited::submit) {
                if (changed) say(Event::Kind::change);
                changed = false;
                say(Event::Kind::submit);
                pending_.assign(edits.begin() + static_cast<std::ptrdiff_t>(i) + 1, edits.end());
                break;
            }
            if (did == Edited::leave) leave();
            if (did == Edited::next || did == Edited::previous) {
                if (changed) say(Event::Kind::change);
                changed = false;
                const auto n = static_cast<std::ptrdiff_t>(targets.size());
                const std::ptrdiff_t next = ((at - targets.data()) + (did == Edited::next ? 1 : -1) + n) % n;
                at = &targets[static_cast<std::size_t>(next)];
                take(*at), show(*at), walked_to(*at);
                break;
            }
        }
        if (changed) say(Event::Kind::change);
        if (clipboard_ != before) ++copies_;
        if (!pointing_) hover_key_ = 0, hover_name_.clear();
        return out;
    }
    if (was_typing) return out;  // the Escape that left the field is not also "back"
    if (c.back) out.push_back({Event::Kind::back, key_, {}, 0});
    if (!at || given) return out;
    if (!pointing_) hover_key_ = 0, hover_name_.clear();
    if (c.tab != 0) {
        const auto n = static_cast<std::ptrdiff_t>(targets.size());
        const std::ptrdiff_t next = ((at - targets.data()) + (c.tab > 0 ? 1 : -1) + n) % n;
        at = &targets[static_cast<std::size_t>(next)];
        take(*at), held_ = false;
        show(*at), walked_to(*at);
        return out;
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
        if (best) take(*best), at = best, held_ = false, show(*best), walked_to(*best);
    }
    if (c.accept && at->node->kind == Kind::field) type_into(at->key, *at->node);
    else if (c.accept) press(*at);
    return out;
}

}  // namespace aether::ui
