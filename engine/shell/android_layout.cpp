// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell/android_layout.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <set>

namespace atlan::shell::android {
namespace {
enum class Mode { exactly, at_most, unspecified };
struct Spec {
    Mode mode{Mode::unspecified};
    float size{};
};

float resolve(float desired, Spec spec) {
    switch (spec.mode) {
    case Mode::exactly: return spec.size;
    case Mode::at_most: return std::min(desired, spec.size);
    case Mode::unspecified: return desired;
    }
    return desired;
}

// ViewGroup.getChildMeasureSpec: what a child of this dimension may take inside `parent` less `used`.
Spec child_spec(Spec parent, float used, float dimension) {
    const float room = std::max(0.0f, parent.size - used);
    if (dimension >= 0) return {Mode::exactly, dimension};
    if (dimension == View::match_parent)
        return parent.mode == Mode::unspecified ? Spec{Mode::unspecified, 0} : Spec{parent.mode, room};
    return parent.mode == Mode::unspecified ? Spec{Mode::unspecified, 0} : Spec{Mode::at_most, room};
}

bool gone(const View& v) { return v.visibility == Visibility::gone; }

void measure(View& view, Spec width, Spec height);

void measure_leaf(View& view, Spec width, Spec height) {
    const float pad_w = view.padding_left + view.padding_right, pad_h = view.padding_top + view.padding_bottom;
    Size content;
    if (view.content) {
        const float max_width = width.mode == Mode::unspecified ? std::numeric_limits<float>::max() : std::max(0.0f, width.size - pad_w);
        content = view.content(max_width);
    }
    view.measured = {resolve(content.width + pad_w, width), resolve(content.height + pad_h, height)};
}

void measure_frame(View& view, Spec width, Spec height) {
    const float pad_w = view.padding_left + view.padding_right, pad_h = view.padding_top + view.padding_bottom;
    float max_w = 0, max_h = 0;
    for (auto& child : view.children) {
        if (gone(*child)) continue;
        const float mw = child->margin_left + child->margin_right, mh = child->margin_top + child->margin_bottom;
        measure(*child, child_spec(width, pad_w + mw, child->width), child_spec(height, pad_h + mh, child->height));
        max_w = std::max(max_w, child->measured.width + mw);
        max_h = std::max(max_h, child->measured.height + mh);
    }
    view.measured = {resolve(max_w + pad_w, width), resolve(max_h + pad_h, height)};
    // Children that fill the parent are measured again once the parent knows its size.
    for (auto& child : view.children) {
        if (gone(*child)) continue;
        if (child->width != View::match_parent && child->height != View::match_parent) continue;
        const float mw = child->margin_left + child->margin_right, mh = child->margin_top + child->margin_bottom;
        const Spec w = child->width == View::match_parent ? Spec{Mode::exactly, std::max(0.0f, view.measured.width - pad_w - mw)}
                                                           : child_spec({Mode::exactly, view.measured.width}, pad_w + mw, child->width);
        const Spec h = child->height == View::match_parent ? Spec{Mode::exactly, std::max(0.0f, view.measured.height - pad_h - mh)}
                                                            : child_spec({Mode::exactly, view.measured.height}, pad_h + mh, child->height);
        measure(*child, w, h);
    }
}

void measure_linear(View& view, Spec width, Spec height) {
    const bool vertical = view.vertical;
    const Spec main_spec = vertical ? height : width, cross_spec = vertical ? width : height;
    const float pad_main = vertical ? view.padding_top + view.padding_bottom : view.padding_left + view.padding_right;
    const float pad_cross = vertical ? view.padding_left + view.padding_right : view.padding_top + view.padding_bottom;
    auto main_of = [&](const View& c) { return vertical ? c.height : c.width; };
    auto cross_of = [&](const View& c) { return vertical ? c.width : c.height; };
    auto main_margin = [&](const View& c) { return vertical ? c.margin_top + c.margin_bottom : c.margin_left + c.margin_right; };
    auto cross_margin = [&](const View& c) { return vertical ? c.margin_left + c.margin_right : c.margin_top + c.margin_bottom; };
    auto measured_main = [&](const View& c) { return vertical ? c.measured.height : c.measured.width; };
    auto measured_cross = [&](const View& c) { return vertical ? c.measured.width : c.measured.height; };
    auto do_measure = [&](View& c, Spec main, Spec cross) { vertical ? measure(c, cross, main) : measure(c, main, cross); };

    float total = 0, max_cross = 0, weights = 0;
    for (auto& child : view.children) {
        if (gone(*child)) continue;
        weights += child->weight;
        // A weighted child with no size of its own takes only its share, given out below.
        if (child->weight > 0 && main_of(*child) == 0 && main_spec.mode == Mode::exactly) {
            total += main_margin(*child);
            continue;
        }
        do_measure(*child, child_spec(main_spec, pad_main + total + main_margin(*child), main_of(*child)),
                   child_spec(cross_spec, pad_cross + cross_margin(*child), cross_of(*child)));
        total += measured_main(*child) + main_margin(*child);
        max_cross = std::max(max_cross, measured_cross(*child) + cross_margin(*child));
    }
    const float own_main = resolve(total + pad_main, main_spec);
    const float remaining = own_main - pad_main - total;
    if (weights > 0 && remaining != 0) {
        for (auto& child : view.children) {
            if (gone(*child) || child->weight <= 0) continue;
            const bool skipped = main_of(*child) == 0 && main_spec.mode == Mode::exactly;
            const float base = skipped ? 0 : measured_main(*child);
            const float share = std::max(0.0f, base + remaining * child->weight / weights);
            do_measure(*child, {Mode::exactly, share}, child_spec(cross_spec, pad_cross + cross_margin(*child), cross_of(*child)));
            max_cross = std::max(max_cross, measured_cross(*child) + cross_margin(*child));
        }
    }
    const float own_cross = resolve(max_cross + pad_cross, cross_spec);
    for (auto& child : view.children) {
        if (gone(*child) || cross_of(*child) != View::match_parent) continue;
        do_measure(*child, {Mode::exactly, measured_main(*child)}, {Mode::exactly, std::max(0.0f, own_cross - pad_cross - cross_margin(*child))});
    }
    view.measured = vertical ? Size{own_cross, own_main} : Size{own_main, own_cross};
}

// RelativeLayout: children are placed in an order where every anchor comes before the views that refer to it.
std::vector<View*> relative_order(View& view) {
    std::vector<View*> order, pending;
    for (auto& child : view.children) pending.push_back(child.get());
    std::set<std::uint32_t> placed_ids, known_ids;
    for (auto& child : view.children) if (child->id) known_ids.insert(child->id);
    while (!pending.empty()) {
        bool progress = false;
        for (auto it = pending.begin(); it != pending.end();) {
            bool ready = true;
            for (const auto& [rule, anchor] : (*it)->rules) {
                const bool parent_rule = rule >= Rule::align_parent_left;
                if (!parent_rule && known_ids.count(anchor) && !placed_ids.count(anchor)) ready = false;
            }
            if (ready) {
                order.push_back(*it);
                if ((*it)->id) placed_ids.insert((*it)->id);
                it = pending.erase(it);
                progress = true;
            } else {
                ++it;
            }
        }
        if (!progress) {  // a circular dependency: place the rest in file order
            order.insert(order.end(), pending.begin(), pending.end());
            break;
        }
    }
    return order;
}

void place_relative(View& view, float width, float height, Spec width_spec, Spec height_spec) {
    std::map<std::uint32_t, View*> by_id;
    for (auto& child : view.children) if (child->id) by_id[child->id] = child.get();
    auto rule = [](const View& c, Rule r) -> std::optional<std::uint32_t> {
        const auto found = c.rules.find(r);
        if (found == c.rules.end()) return std::nullopt;
        return found->second;
    };
    auto anchor = [&](std::optional<std::uint32_t> id) -> View* {
        if (!id) return nullptr;
        const auto found = by_id.find(*id);
        return found == by_id.end() ? nullptr : found->second;
    };
    for (View* c : relative_order(view)) {
        // Horizontal bounds of the child's box (without its margins).
        std::optional<float> left, right, top, bottom;
        if (View* a = anchor(rule(*c, Rule::right_of))) left = a->frame.x + a->frame.width + a->margin_right + c->margin_left;
        if (View* a = anchor(rule(*c, Rule::left_of))) right = a->frame.x - a->margin_left - c->margin_right;
        if (View* a = anchor(rule(*c, Rule::align_left))) left = a->frame.x + c->margin_left;
        if (View* a = anchor(rule(*c, Rule::align_right))) right = a->frame.x + a->frame.width - c->margin_right;
        if (rule(*c, Rule::align_parent_left)) left = view.padding_left + c->margin_left;
        if (rule(*c, Rule::align_parent_right)) right = width - view.padding_right - c->margin_right;
        if (View* a = anchor(rule(*c, Rule::below))) top = a->frame.y + a->frame.height + a->margin_bottom + c->margin_top;
        if (View* a = anchor(rule(*c, Rule::above))) bottom = a->frame.y - a->margin_top - c->margin_bottom;
        if (View* a = anchor(rule(*c, Rule::align_top))) top = a->frame.y + c->margin_top;
        if (View* a = anchor(rule(*c, Rule::align_bottom))) bottom = a->frame.y + a->frame.height - c->margin_bottom;
        if (rule(*c, Rule::align_parent_top)) top = view.padding_top + c->margin_top;
        if (rule(*c, Rule::align_parent_bottom)) bottom = height - view.padding_bottom - c->margin_bottom;
        const bool center_h = rule(*c, Rule::center_in_parent) || rule(*c, Rule::center_horizontal);
        const bool center_v = rule(*c, Rule::center_in_parent) || rule(*c, Rule::center_vertical);

        auto axis_spec = [](std::optional<float> lo, std::optional<float> hi, float dimension, float low_edge, float high_edge, Spec parent) {
            const float a = lo.value_or(low_edge), b = hi.value_or(high_edge);
            if (dimension >= 0) return Spec{Mode::exactly, dimension};
            const float room = std::max(0.0f, b - a);
            if (parent.mode == Mode::unspecified && !(lo && hi)) return Spec{Mode::unspecified, 0};
            if (dimension == View::match_parent) return Spec{Mode::exactly, room};
            return Spec{Mode::at_most, room};
        };
        const Spec ws = axis_spec(left, right, c->width, view.padding_left + c->margin_left, width - view.padding_right - c->margin_right, width_spec);
        const Spec hs = axis_spec(top, bottom, c->height, view.padding_top + c->margin_top, height - view.padding_bottom - c->margin_bottom, height_spec);
        if (gone(*c)) c->measured = {};
        else measure(*c, ws, hs);
        const float w = c->measured.width, h = c->measured.height;
        float x, y;
        if (left) x = *left;
        else if (right) x = *right - w;
        else if (center_h) x = (width - w) / 2;
        else x = view.padding_left + c->margin_left;
        if (top) y = *top;
        else if (bottom) y = *bottom - h;
        else if (center_v) y = (height - h) / 2;
        else y = view.padding_top + c->margin_top;
        c->frame = {x, y, w, h};
    }
}

void measure_relative(View& view, Spec width, Spec height) {
    const float big = 100000;
    const float try_w = width.mode == Mode::unspecified ? big : width.size, try_h = height.mode == Mode::unspecified ? big : height.size;
    place_relative(view, try_w, try_h, width, height);
    float max_right = 0, max_bottom = 0;
    for (auto& c : view.children) {
        if (gone(*c)) continue;
        max_right = std::max(max_right, c->frame.x + c->frame.width + c->margin_right);
        max_bottom = std::max(max_bottom, c->frame.y + c->frame.height + c->margin_bottom);
    }
    const float own_w = width.mode == Mode::exactly ? width.size : resolve(max_right + view.padding_right, width);
    const float own_h = height.mode == Mode::exactly ? height.size : resolve(max_bottom + view.padding_bottom, height);
    // A view that wraps its children places them again once its size is known (right, bottom and centre rules).
    if (own_w != try_w || own_h != try_h) place_relative(view, own_w, own_h, {Mode::exactly, own_w}, {Mode::exactly, own_h});
    view.measured = {own_w, own_h};
}

void measure(View& view, Spec width, Spec height) {
    switch (view.container) {
    case Container::none: measure_leaf(view, width, height); break;
    case Container::frame: measure_frame(view, width, height); break;
    case Container::linear: measure_linear(view, width, height); break;
    case Container::relative: measure_relative(view, width, height); break;
    }
}

void place(View& view);

void place_frame(View& view) {
    for (auto& c : view.children) {
        if (gone(*c)) continue;
        const int g = c->layout_gravity >= 0 ? c->layout_gravity : gravity::top | gravity::left;
        const float inner_w = view.frame.width - view.padding_left - view.padding_right;
        const float inner_h = view.frame.height - view.padding_top - view.padding_bottom;
        float x = view.padding_left + c->margin_left, y = view.padding_top + c->margin_top;
        switch (g & gravity::horizontal_mask) {
        case gravity::center_horizontal: x = view.padding_left + (inner_w - c->measured.width) / 2 + c->margin_left - c->margin_right; break;
        case gravity::right: x = view.frame.width - view.padding_right - c->margin_right - c->measured.width; break;
        default: break;
        }
        switch (g & gravity::vertical_mask) {
        case gravity::center_vertical: y = view.padding_top + (inner_h - c->measured.height) / 2 + c->margin_top - c->margin_bottom; break;
        case gravity::bottom: y = view.frame.height - view.padding_bottom - c->margin_bottom - c->measured.height; break;
        default: break;
        }
        c->frame = {x, y, c->measured.width, c->measured.height};
    }
}

void place_linear(View& view) {
    const bool vertical = view.vertical;
    float used = 0;
    for (auto& c : view.children)
        if (!gone(*c)) used += vertical ? c->measured.height + c->margin_top + c->margin_bottom : c->measured.width + c->margin_left + c->margin_right;
    const float inner_main = vertical ? view.frame.height - view.padding_top - view.padding_bottom : view.frame.width - view.padding_left - view.padding_right;
    const float inner_cross = vertical ? view.frame.width - view.padding_left - view.padding_right : view.frame.height - view.padding_top - view.padding_bottom;
    // The parent's gravity along the main axis moves the whole row; across it, it places each child.
    const int main_g = vertical ? view.gravity & gravity::vertical_mask : view.gravity & gravity::horizontal_mask;
    float pos = vertical ? view.padding_top : view.padding_left;
    if (main_g == (vertical ? gravity::center_vertical : gravity::center_horizontal)) pos += (inner_main - used) / 2;
    else if (main_g == (vertical ? gravity::bottom : gravity::right)) pos += inner_main - used;
    for (auto& c : view.children) {
        if (gone(*c)) continue;
        const int g = c->layout_gravity >= 0 ? c->layout_gravity : view.gravity;
        const int cross_g = vertical ? g & gravity::horizontal_mask : g & gravity::vertical_mask;
        const float cross_size = vertical ? c->measured.width : c->measured.height;
        const float lead = vertical ? c->margin_left : c->margin_top, trail = vertical ? c->margin_right : c->margin_bottom;
        float cross = (vertical ? view.padding_left : view.padding_top) + lead;
        if (cross_g == (vertical ? gravity::center_horizontal : gravity::center_vertical)) cross = (vertical ? view.padding_left : view.padding_top) + (inner_cross - cross_size) / 2 + lead - trail;
        else if (cross_g == (vertical ? gravity::right : gravity::bottom)) cross = (vertical ? view.frame.width - view.padding_right : view.frame.height - view.padding_bottom) - trail - cross_size;
        if (vertical) {
            pos += c->margin_top;
            c->frame = {cross, pos, c->measured.width, c->measured.height};
            pos += c->measured.height + c->margin_bottom;
        } else {
            pos += c->margin_left;
            c->frame = {pos, cross, c->measured.width, c->measured.height};
            pos += c->measured.width + c->margin_right;
        }
    }
}

void place(View& view) {
    switch (view.container) {
    case Container::none: break;
    case Container::frame: place_frame(view); break;
    case Container::linear: place_linear(view); break;
    case Container::relative: break;  // placed while measuring
    }
    for (auto& c : view.children) place(*c);
}
}

void layout(View& root, float width, float height) {
    measure(root, {Mode::exactly, width}, {Mode::exactly, height});
    root.frame = {0, 0, root.measured.width, root.measured.height};
    place(root);
}

View* find(View& root, std::uint32_t id) {
    if (root.id == id) return &root;
    for (auto& c : root.children)
        if (View* found = find(*c, id)) return found;
    return nullptr;
}
}
