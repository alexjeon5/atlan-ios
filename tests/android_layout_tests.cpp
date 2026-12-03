// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic view trees measured and placed as FrameLayout, LinearLayout and RelativeLayout do it, and element trees
// inflated into views (sizes, margins, padding, gravity, weights, rules, visibility).
#include "shell/android_inflate.hpp"
#include "shell/android_layout.hpp"
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace atlan::shell::android;
unsigned checks{};
void check(bool result, const char* message) {
    ++checks;
    if (!result) throw std::runtime_error(message);
}
bool near(float a, float b) { return std::fabs(a - b) < 0.01f; }
bool at(const View& v, float x, float y, float w, float h) {
    return near(v.frame.x, x) && near(v.frame.y, y) && near(v.frame.width, w) && near(v.frame.height, h);
}

View& add(View& parent, Container container, float width, float height) {
    parent.children.push_back(std::make_unique<View>());
    View& v = *parent.children.back();
    v.container = container;
    v.width = width;
    v.height = height;
    return v;
}
View& leaf(View& parent, float content_w, float content_h, float width = View::wrap_content, float height = View::wrap_content) {
    View& v = add(parent, Container::none, width, height);
    v.content = [content_w, content_h](float) { return Size{content_w, content_h}; };
    return v;
}

void frame_layout() {
    View root;
    root.container = Container::frame;
    root.width = root.height = View::match_parent;
    View& image = leaf(root, 100, 50);
    image.margin_left = 67;
    image.margin_top = 72;
    View& fill = leaf(root, 10, 10, View::match_parent, View::match_parent);
    View& centred = leaf(root, 40, 20);
    centred.layout_gravity = gravity::center_horizontal | gravity::center_vertical;
    View& corner = leaf(root, 30, 30);
    corner.layout_gravity = gravity::right | gravity::bottom;
    corner.margin_right = 5;
    View& hidden = leaf(root, 500, 500);
    hidden.visibility = Visibility::gone;
    layout(root, 800, 480);
    check(at(root, 0, 0, 800, 480), "the root fills the window");
    check(at(image, 67, 72, 100, 50), "a wrapped picture at its margins");
    check(at(fill, 0, 0, 800, 480), "a child that fills its parent");
    check(at(centred, 380, 230, 40, 20), "a centred child");
    check(at(corner, 765, 450, 30, 30), "a child in the bottom right corner");
}

void linear_layout() {
    View root;
    root.container = Container::linear;  // horizontal
    root.width = root.height = View::match_parent;
    root.gravity = gravity::center_vertical;
    root.padding_left = 10;
    View& a = leaf(root, 57, 52);
    a.margin_left = 13;
    View& b = leaf(root, 57, 52);
    b.margin_left = 10;
    View& weighted = leaf(root, 0, 20, 0, View::wrap_content);
    weighted.weight = 1;
    View& c = leaf(root, 50, 30);
    layout(root, 400, 64);
    check(at(a, 23, 6, 57, 52), "the first button after the padding and its margin, centred vertically");
    check(at(b, 90, 6, 57, 52), "the second button after the first");
    check(near(weighted.frame.x, 147) && near(weighted.frame.width, 203), "a weighted child takes the rest");
    check(at(c, 350, 17, 50, 30), "the last child after the weighted one");

    View column;
    column.container = Container::linear;
    column.vertical = true;
    column.width = View::wrap_content;
    column.height = View::wrap_content;
    View& one = leaf(column, 30, 10);
    View& two = leaf(column, 60, 15);
    two.margin_top = 5;
    View& stretched = leaf(column, 5, 5, View::match_parent, View::wrap_content);
    layout(column, 300, 300);  // the root is told its size exactly
    check(at(one, 0, 0, 30, 10) && at(two, 0, 15, 60, 15), "a column stacks its children with their margins");
    check(near(stretched.frame.width, 300), "a child that fills the column's width");
}

void relative_layout() {
    // The car units' top bar: buttons left of the exit button, the title on the left, a line at the bottom.
    View root;
    root.container = Container::relative;
    root.width = View::match_parent;
    root.height = 57;
    View& exit = leaf(root, 0, 0, 57, 52);
    exit.id = 1;
    exit.margin_top = 2;
    exit.margin_right = 13;
    exit.rules[Rule::align_parent_right] = 1;
    View& buttons = add(root, Container::linear, View::wrap_content, View::wrap_content);
    buttons.id = 2;
    buttons.margin_top = 2;
    buttons.margin_right = 10;
    buttons.rules[Rule::left_of] = 1;
    View& b1 = leaf(buttons, 0, 0, 57, 52);
    b1.margin_right = 9;
    View& b2 = leaf(buttons, 0, 0, 57, 52);
    b2.margin_right = 9;
    View& title = leaf(root, 10, 10, View::wrap_content, 57);
    title.margin_left = 26;
    title.rules[Rule::left_of] = 2;
    title.rules[Rule::align_parent_left] = 1;
    title.rules[Rule::align_parent_top] = 1;
    View& line = leaf(root, 0, 0, View::match_parent, 2);
    line.rules[Rule::align_parent_bottom] = 1;
    View& centred = leaf(root, 20, 20);
    centred.rules[Rule::center_in_parent] = 1;
    View& below = leaf(root, 10, 10);
    below.rules[Rule::below] = 1;
    layout(root, 800, 57);
    check(at(exit, 730, 2, 57, 52), "a view aligned to the parent's right edge");
    check(at(buttons, 588, 2, 132, 52), "a row left of its anchor, with both margins");
    check(at(b2, 66, 0, 57, 52), "the row's own children");
    check(near(title.frame.x, 26), "a view between the parent's left edge and an anchor starts at the left");
    check(at(line, 0, 55, 800, 2), "a line at the parent's bottom");
    check(at(centred, 390, 18.5f, 20, 20), "a centred view");
    check(near(below.frame.y, 54), "a view below its anchor, after the anchor's margin");

    // A wrapping RelativeLayout takes the size of what it holds.
    View wrap;
    wrap.container = Container::frame;
    View& inner = add(wrap, Container::relative, View::wrap_content, View::wrap_content);
    View& x = leaf(inner, 40, 30);
    x.margin_left = 5;
    layout(wrap, 800, 480);
    check(near(inner.frame.width, 45) && near(inner.frame.height, 30), "a wrapping RelativeLayout takes its content's size");
    check(find(root, 2) == &buttons && find(root, 99) == nullptr, "views are found by id");
}

XmlAttribute attribute(const char* name, ValueType type, std::uint32_t data) {
    XmlAttribute a;
    a.ns = "http://schemas.android.com/apk/res/android";
    a.name = name;
    a.value.type = type;
    a.value.data = data;
    return a;
}

void inflating() {
    XmlElement root;
    root.name = "RelativeLayout";
    root.attributes = {attribute("layout_width", ValueType::int_dec, 0xffffffff), attribute("layout_height", ValueType::dimension, 0x4101)};
    XmlElement button;
    button.name = "Button";
    button.attributes = {attribute("id", ValueType::reference, 0x7f0a0001), attribute("layout_width", ValueType::dimension, 0x3901),
                         attribute("layout_height", ValueType::dimension, 0x3401), attribute("layout_marginLeft", ValueType::dimension, 0xd01),
                         attribute("layout_alignParentRight", ValueType::boolean, 0xffffffff), attribute("visibility", ValueType::int_dec, 2),
                         attribute("gravity", ValueType::int_hex, 0x11)};
    XmlElement text;
    text.name = "TextView";
    text.attributes = {attribute("layout_toLeftOf", ValueType::reference, 0x7f0a0001), attribute("layout_weight", ValueType::floating, 0x3f800000),
                       attribute("paddingTop", ValueType::dimension, 0x901), attribute("layout_width", ValueType::int_dec, 0xfffffffe)};
    root.children = {button, text};
    const ResourceTable resources;
    Device device;
    int decorated = 0;
    auto view = inflate(root, resources, device, [&](View& v, const XmlElement&) { ++decorated; v.user = nullptr; });
    check(decorated == 3, "every view is decorated");
    check(view->container == Container::relative && view->width == View::match_parent && near(view->height, 65), "a container's kind and size");
    const View& b = *view->children[0];
    check(b.id == 0x7f0a0001 && near(b.width, 57) && near(b.height, 52) && near(b.margin_left, 13), "a view's id, size and margin");
    check(b.rules.count(Rule::align_parent_right) && b.visibility == Visibility::gone && b.gravity == 0x11, "a view's rule, visibility and gravity");
    const View& t = *view->children[1];
    check(t.rules.at(Rule::left_of) == 0x7f0a0001 && near(t.weight, 1) && near(t.padding_top, 9) && t.width == View::wrap_content,
          "an anchor rule, a weight, padding and wrap_content");
    device.density = 320;
    XmlElement px;
    px.name = "View";
    px.attributes = {attribute("layout_width", ValueType::dimension, 0x6400)};  // 100px
    check(near(inflate(px, resources, device, nullptr)->width, 50), "pixels are scaled to dp");
}
}

int main() {
    try {
        frame_layout();
        linear_layout();
        relative_layout();
        inflating();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "android layout checks passed: " << checks << '\n';
    return 0;
}
