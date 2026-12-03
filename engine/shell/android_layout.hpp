// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The Android view layout rules for an app's own screens, without the platform: a tree of views as a layout file
// describes it is measured and placed the way FrameLayout, LinearLayout and RelativeLayout do it. Sizes are in dp.
// What is drawn is the embedder's business; it only reads each view's frame.
namespace atlan::shell::android {

enum class Container { none, frame, linear, relative };
enum class Visibility { visible, invisible, gone };

// Gravity bits as android.view.Gravity encodes them.
namespace gravity {
constexpr int left = 0x03, right = 0x05, center_horizontal = 0x01, fill_horizontal = 0x07;
constexpr int top = 0x30, bottom = 0x50, center_vertical = 0x10, fill_vertical = 0x70;
constexpr int horizontal_mask = 0x07, vertical_mask = 0x70;
}

// RelativeLayout rules.
enum class Rule {
    left_of, right_of, above, below, align_left, align_right, align_top, align_bottom,
    align_parent_left, align_parent_right, align_parent_top, align_parent_bottom,
    center_in_parent, center_horizontal, center_vertical,
};

struct Size { float width{}, height{}; };
struct Frame { float x{}, y{}, width{}, height{}; };

struct View {
    static constexpr float match_parent = -1, wrap_content = -2;
    std::string kind;            // the element name, for the embedder
    std::uint32_t id{};          // android:id, 0 if none
    Container container{Container::none};
    Visibility visibility{Visibility::visible};
    float width{wrap_content}, height{wrap_content};  // layout_width/height: dp, match_parent or wrap_content
    float margin_left{}, margin_top{}, margin_right{}, margin_bottom{};
    float padding_left{}, padding_top{}, padding_right{}, padding_bottom{};
    int gravity{};               // gravity: where a container puts its children / a text its text
    int layout_gravity{-1};      // layout_gravity in a FrameLayout or LinearLayout; -1 unset
    float weight{};              // layout_weight in a LinearLayout
    bool vertical{};             // LinearLayout orientation
    std::map<Rule, std::uint32_t> rules;  // RelativeLayout rules; the value is the anchor id (1 for parent rules)
    // A leaf's own content size for a width it may use (e.g. an image's size, a text's lines); nullptr: none.
    std::function<Size(float max_width)> content;
    std::vector<std::unique_ptr<View>> children;
    std::shared_ptr<void> user;  // the embedder's object for this view

    Frame frame;                 // the result, relative to the parent
    Size measured;
};

// Measures and places `root` in a window of the given size (its frame is then 0,0 and the measured size).
void layout(View& root, float width, float height);
// The view with this id in the tree, or nullptr.
View* find(View& root, std::uint32_t id);
}
