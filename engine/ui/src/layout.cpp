#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <system_error>

#include <yoga/Yoga.h>

#include "aether/ui/ui.h"

namespace aether::ui {
namespace {

constexpr float kFontSize = 24;

// A value of a checked style: a number, or a percentage of what holds it.
struct Length {
    float value = 0;
    bool percent = false;
};
std::optional<Length> length(const Node& n, std::string_view key) {
    const Json* v = n.style.find(key);
    if (!v) return std::nullopt;
    if (const auto number = v->as_number()) return Length{static_cast<float>(*number), false};
    const std::string* text = v->as_string();
    float out = 0;
    if (!text || std::from_chars(text->data(), text->data() + text->size(), out).ec != std::errc{}) return std::nullopt;
    return Length{out, true};
}
std::optional<float> amount(const Node& n, std::string_view key) {
    const auto l = length(n, key);
    return l && !l->percent ? std::optional(l->value) : std::nullopt;
}
std::string_view word(const Node& n, std::string_view key) {
    const Json* v = n.style.find(key);
    return v && v->as_string() ? std::string_view(*v->as_string()) : std::string_view();
}

// What text takes over from what holds it.
struct Inherited {
    float size = kFontSize;
    std::string_view font;
};

struct Measured {
    const Fonts* fonts;
    const Node* node;
    Inherited text;
};

YGSize measure(YGNodeConstRef node, float width, YGMeasureMode width_mode, float height, YGMeasureMode height_mode) {
    const Measured& m = *static_cast<const Measured*>(YGNodeGetContext(node));
    if (m.node->kind == Kind::field) {  // as high as a line, or three, whatever is in it
        const float lines = m.node->multiline ? 3.0f : 1.0f;
        const float high = lines * wrap(*m.fonts, "x", m.text.font, m.text.size, 1e9f).height;
        return {width_mode == YGMeasureModeUndefined ? 0.0f : width, height_mode == YGMeasureModeExactly ? height : high};
    }
    const float most = width_mode == YGMeasureModeUndefined ? std::numeric_limits<float>::infinity() : width;
    const Text t = wrap(*m.fonts, m.node->text, m.text.font, m.text.size, most);
    YGSize out{width_mode == YGMeasureModeExactly ? width : std::min(t.width, most), t.height};
    if (height_mode == YGMeasureModeExactly) out.height = height;
    return out;
}

struct Freed {
    void operator()(YGNode* n) const { YGNodeFreeRecursive(n); }
    void operator()(YGConfig* c) const { YGConfigFree(c); }
};

void apply(YGNodeRef y, const Node& n) {
    const auto set = [&](std::string_view key, auto plain, auto percent) {
        if (const auto l = length(n, key)) l->percent ? percent(y, l->value) : plain(y, l->value);
    };
    const auto edge = [&](std::string_view key, YGEdge e, auto plain, auto percent) {
        if (const auto l = length(n, key)) l->percent ? percent(y, e, l->value) : plain(y, e, l->value);
    };
    const auto choice = [&](std::string_view key, std::initializer_list<std::string_view> words) {
        const std::string_view v = word(n, key);
        int i = 0;
        for (const std::string_view w : words) {
            if (w == v) return i;
            ++i;
        }
        return -1;
    };
    if (const int i = choice("flexDirection", {"column", "column-reverse", "row", "row-reverse"}); i >= 0) YGNodeStyleSetFlexDirection(y, static_cast<YGFlexDirection>(i));
    if (const int i = choice("flexWrap", {"nowrap", "wrap", "wrap-reverse"}); i >= 0) YGNodeStyleSetFlexWrap(y, static_cast<YGWrap>(i));
    if (const int i = choice("justifyContent", {"flex-start", "center", "flex-end", "space-between", "space-around", "space-evenly"}); i >= 0) {
        constexpr YGJustify of[]{YGJustifyFlexStart, YGJustifyCenter, YGJustifyFlexEnd, YGJustifySpaceBetween, YGJustifySpaceAround, YGJustifySpaceEvenly};
        YGNodeStyleSetJustifyContent(y, of[i]);
    }
    const auto align = [&](std::string_view key, void (*into)(YGNodeRef, YGAlign)) {
        constexpr std::string_view words[]{"auto", "flex-start", "center", "flex-end", "stretch", "baseline", "space-between", "space-around", "space-evenly"};
        constexpr YGAlign of[]{YGAlignAuto, YGAlignFlexStart, YGAlignCenter, YGAlignFlexEnd, YGAlignStretch, YGAlignBaseline, YGAlignSpaceBetween,
                               YGAlignSpaceAround, YGAlignSpaceEvenly};
        for (std::size_t i = 0; i < std::size(words); ++i)
            if (word(n, key) == words[i]) into(y, of[i]);
    };
    align("alignItems", YGNodeStyleSetAlignItems);
    align("alignSelf", YGNodeStyleSetAlignSelf);
    align("alignContent", YGNodeStyleSetAlignContent);
    if (word(n, "position") == "absolute") YGNodeStyleSetPositionType(y, YGPositionTypeAbsolute);
    if (word(n, "display") == "none") YGNodeStyleSetDisplay(y, YGDisplayNone);
    if (word(n, "overflow") == "hidden") YGNodeStyleSetOverflow(y, YGOverflowHidden);
    if (scrolls(n)) YGNodeStyleSetOverflow(y, YGOverflowScroll);
    if (const auto v = amount(n, "flex")) {  // as CSS has `flex: N`
        YGNodeStyleSetFlexGrow(y, *v);
        YGNodeStyleSetFlexShrink(y, 1);
        YGNodeStyleSetFlexBasis(y, 0);
    }
    if (const auto v = amount(n, "flexGrow")) YGNodeStyleSetFlexGrow(y, *v);
    if (const auto v = amount(n, "flexShrink")) YGNodeStyleSetFlexShrink(y, *v);
    set("flexBasis", YGNodeStyleSetFlexBasis, YGNodeStyleSetFlexBasisPercent);
    set("width", YGNodeStyleSetWidth, YGNodeStyleSetWidthPercent);
    set("height", YGNodeStyleSetHeight, YGNodeStyleSetHeightPercent);
    set("minWidth", YGNodeStyleSetMinWidth, YGNodeStyleSetMinWidthPercent);
    set("minHeight", YGNodeStyleSetMinHeight, YGNodeStyleSetMinHeightPercent);
    set("maxWidth", YGNodeStyleSetMaxWidth, YGNodeStyleSetMaxWidthPercent);
    set("maxHeight", YGNodeStyleSetMaxHeight, YGNodeStyleSetMaxHeightPercent);
    // All sides first, so that one side's own value wins.
    edge("margin", YGEdgeAll, YGNodeStyleSetMargin, YGNodeStyleSetMarginPercent);
    edge("padding", YGEdgeAll, YGNodeStyleSetPadding, YGNodeStyleSetPaddingPercent);
    constexpr std::pair<std::string_view, YGEdge> sides[]{{"Top", YGEdgeTop}, {"Right", YGEdgeRight}, {"Bottom", YGEdgeBottom}, {"Left", YGEdgeLeft}};
    for (const auto& [side, e] : sides) {
        edge("margin" + std::string(side), e, YGNodeStyleSetMargin, YGNodeStyleSetMarginPercent);
        edge("padding" + std::string(side), e, YGNodeStyleSetPadding, YGNodeStyleSetPaddingPercent);
        std::string lower(side);
        lower[0] = static_cast<char>(lower[0] + ('a' - 'A'));
        edge(lower, e, YGNodeStyleSetPosition, YGNodeStyleSetPositionPercent);
    }
    constexpr std::pair<std::string_view, YGGutter> gaps[]{{"gap", YGGutterAll}, {"rowGap", YGGutterRow}, {"columnGap", YGGutterColumn}};
    for (const auto& [key, gutter] : gaps)
        if (const auto l = length(n, key)) l->percent ? YGNodeStyleSetGapPercent(y, gutter, l->value) : YGNodeStyleSetGap(y, gutter, l->value);
    if (const auto v = amount(n, "borderWidth")) YGNodeStyleSetBorder(y, YGEdgeAll, *v);
}

// The tree twice: Yoga's, and what is told of each in the same order.
struct Build {
    const Fonts& fonts;
    YGConfigRef config;
    std::vector<std::unique_ptr<Measured>> measured;
    std::vector<std::pair<YGNodeRef, Measured*>> nodes;

    YGNodeRef build(const Node& n, Inherited text) {
        if (const auto size = amount(n, "fontSize")) text.size = std::min(*size, 1080.0f);
        if (const std::string_view font = word(n, "font"); !font.empty()) text.font = font;
        YGNodeRef y = YGNodeNewWithConfig(config);
        apply(y, n);
        measured.push_back(std::make_unique<Measured>(Measured{&fonts, &n, text}));
        nodes.emplace_back(y, measured.back().get());
        // A button, slider or toggle with words and no elements holds them as a text of its own would.
        if ((!n.text.empty() || n.kind == Kind::field) && n.children.empty()) {
            YGNodeSetContext(y, measured.back().get());
            YGNodeSetMeasureFunc(y, &measure);
        }
        for (std::size_t i = 0; i < n.children.size(); ++i) {
            const YGNodeRef child = build(n.children[i], text);
            // What is in something that scrolls keeps its height, and goes past the end.
            if (scrolls(n) && !amount(n.children[i], "flexShrink") && !amount(n.children[i], "flex")) YGNodeStyleSetFlexShrink(child, 0);
            YGNodeInsertChild(y, child, i);
        }
        return y;
    }
};

}  // namespace

std::vector<Placed> layout(const Node& root, const Fonts& fonts, float width, float height, const Scrolls* scrolled, std::uint64_t key) {
    const std::unique_ptr<YGConfig, Freed> config(YGConfigNew());
    YGConfigSetUseWebDefaults(config.get(), true);  // row, and things give way: as a browser does it
    YGConfigSetPointScaleFactor(config.get(), 0);   // no rounding: whoever draws knows its pixels
    Build build{fonts, config.get(), {}, {}};
    // The screen holds the root.
    const std::unique_ptr<YGNode, Freed> screen(YGNodeNewWithConfig(config.get()));
    YGNodeStyleSetWidth(screen.get(), width);
    YGNodeStyleSetHeight(screen.get(), height);
    const YGNodeRef top = build.build(root, {});
    if (!length(root, "width") && word(root, "position") != "absolute") YGNodeStyleSetFlexGrow(top, 1);
    YGNodeInsertChild(screen.get(), top, 0);
    YGNodeCalculateLayout(screen.get(), width, height, YGDirectionLTR);

    std::vector<Placed> out;
    std::size_t next = 0;
    const auto walk = [&](const auto& self, const Node& n, float x, float y, std::size_t parent, bool shown) -> void {
        const auto [yoga, info] = build.nodes[next++];
        shown = shown && word(n, "display") != "none";
        const std::size_t at = out.size();
        if (shown) {
            Placed p{.node = &n, .x = x + YGNodeLayoutGetLeft(yoga), .y = y + YGNodeLayoutGetTop(yoga), .width = YGNodeLayoutGetWidth(yoga),
                     .height = YGNodeLayoutGetHeight(yoga), .parent = parent, .text = {}, .font_size = info->text.size};
            const auto edge = [&](YGEdge e) { return YGNodeLayoutGetPadding(yoga, e) + YGNodeLayoutGetBorder(yoga, e); };
            p.inner_x = p.x + edge(YGEdgeLeft);
            p.inner_y = p.y + edge(YGEdgeTop);
            p.inner_width = p.width - edge(YGEdgeLeft) - edge(YGEdgeRight);
            p.inner_height = p.height - edge(YGEdgeTop) - edge(YGEdgeBottom);
            if (n.kind != Kind::field && !n.text.empty() && n.children.empty()) p.text = wrap(fonts, n.text, info->text.font, info->text.size, p.inner_width);
            out.push_back(std::move(p));
        }
        const float left = x + YGNodeLayoutGetLeft(yoga);
        float upper = y + YGNodeLayoutGetTop(yoga);
        if (shown && scrolls(n)) {
            // As far as the lowest of what is in it, with the padding under that.
            float lowest = 0;
            for (std::uint32_t i = 0; i < YGNodeGetChildCount(yoga); ++i) {
                const YGNodeRef child = YGNodeGetChild(const_cast<YGNodeRef>(yoga), i);
                if (YGNodeStyleGetDisplay(child) == YGDisplayNone) continue;
                lowest = std::max(lowest, YGNodeLayoutGetTop(child) + YGNodeLayoutGetHeight(child) + YGNodeLayoutGetMargin(child, YGEdgeBottom));
            }
            Placed& p = out[at];
            p.scrolls = true;
            p.most = std::max(lowest + YGNodeLayoutGetPadding(yoga, YGEdgeBottom) + YGNodeLayoutGetBorder(yoga, YGEdgeBottom) - p.height, 0.0f);
            float to = n.stick_end ? kAtEnd : 0;
            if (scrolled)
                if (const auto found = scrolled->find({key, n.name}); found != scrolled->end()) to = found->second;
            p.offset = std::clamp(to, 0.0f, p.most);
            upper -= p.offset;
        }
        for (const Node& child : n.children) self(self, child, left, upper, at, shown);
    };
    walk(walk, root, 0, 0, 0, true);
    return out;
}

}  // namespace aether::ui
