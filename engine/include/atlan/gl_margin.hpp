// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "atlan/gles.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace atlan {
// GlBackend decorator that shows the guest's frame inside a wider target: `left` and `right` extra columns of
// target pixels beside the guest's own surface. Everything the guest draws keeps its place (guest pixel x lands on
// target pixel x + left), and a draw whose viewport reaches the guest's left or right edge also fills that side's
// margin with what it puts past the edge, the way a wider screen would show it. A scene the guest lays out for its
// surface (a map) so runs on under the margins, while anything placed inside the surface (buttons, text) stays.
// Nothing on the surface moves or stretches; draws that end on an edge are continued into the margin by drawing them
// once more into the margin alone:
// - a picture of the screen the guest read back (glReadPixels, then uploaded as a texture: menu backgrounds, screen
//   changes) gets the margin's own pixels from the moment it was read, so the margin shows what really was there;
// - another tall picture (half the height or more, across the width or from one side: a junction view) gets its edge
//   blurred out over the margin;
// - a bar or band (the sky, a title bar) gets its edge column drawn straight out.
// That needs the draw's positions, so the app names its position attribute and the matrix that takes it to clip
// space (set_scene_names); a button or small panel at one edge is left alone.
//
// Each vertex shader is rewritten to end with a clip-space x transform taken from a host uniform; viewports that
// touch an edge are widened over the margin and the uniform keeps the guest's pixels in place. Read-backs shift by
// `left`. The wrapped backend's surface must be guest width + left + right wide. With both margins 0 the guest's
// frame comes out unchanged.
class MarginGlBackend final : public GlBackend {
public:
    explicit MarginGlBackend(GlBackend& inner) : inner_(inner) {}
    // Any thread; applied before the guest's next call. `guest_width` is the guest's surface width in pixels.
    void set_layout(std::uint32_t guest_width, std::uint32_t left, std::uint32_t right) noexcept;
    // Before the first call: the vertex attribute holding positions and the mat4 uniform that maps them to clip
    // space (gl_Position = matrix * position). Without them no draw is stretched over the margins.
    void set_scene_names(std::string position_attribute, std::string clip_matrix);
    // Guest thread, like every GlBackend call.
    GlResult execute(const GlCall& call) override;
    // A vertex shader with the transform appended (its main renamed); the source unchanged when it has no main.
    static std::string patch_vertex_shader(const std::string& source);
    // A fragment shader whose texture2D(sampler, uv) reads go through a helper per sampler that blurs vertically
    // while the host's blur uniform is on; the source unchanged when it samples nothing.
    static std::string patch_fragment_shader(const std::string& source);
    static constexpr const char* uniform_name = "atlan_margin_x";  // vec2: clip x' = x * [0] + w * [1]
    static constexpr const char* blur_name = "atlan_margin_blur";  // vec2: [0] on, [1] tap step (texture v units)
private:
    void apply_viewport();
    void set_inner_viewport(std::int32_t x, std::int32_t width);
    void send_transform(const std::array<float, 2>& value);
    GlResult draw(const GlCall& call);
    struct Extent {  // a draw's positions in the guest viewport's NDC
        bool known{}, left{}, right{}, top{}, bottom{};
        float low{}, high{}, under{}, over{};
    };
    [[nodiscard]] Extent extent(const GlCall& draw) const;
    struct Edges { bool left{}, right{}; };
    [[nodiscard]] Edges backdrop_edges(const Extent& e);  // the margins a backdrop draw continues into
    void send_blur(const std::array<float, 2>& value);
    void draw_margin(const GlCall& call, bool left_side, const std::array<float, 2>& transform);
    bool draw_capture_margins(const GlCall& call, const Extent& e);
    void read_margins(const GlCall& call, const GlResult& guest);
    void match_capture(const GlCall& upload);
    void forget_capture(std::uint32_t texture);
    void bind(std::uint32_t unit, std::uint32_t texture);
    std::vector<std::pair<float, float>> bands_;  // NDC y extents of recent band backdrops, newest first
    GlBackend& inner_;
    std::atomic<std::uint64_t> pending_{0};  // (width << 32) | (left << 16) | right; 0 = unchanged
    std::uint32_t width_{}, left_{}, right_{};
    std::int32_t vx_{}, vy_{}, vw_{}, vh_{};  // the guest's viewport
    bool viewport_set_{};
    std::array<float, 2> transform_{1, 0};
    std::int32_t grow_left_{}, grow_right_{};  // margin columns the current viewport is widened by
    std::uint32_t program_{};
    std::set<std::uint32_t> vertex_shaders_;
    std::map<std::uint32_t, std::int32_t> locations_;          // program -> uniform location (-1: none)
    std::string position_name_, matrix_name_;
    struct Scene { std::int32_t position{-1}, matrix{-1}; bool has_matrix{}; std::array<float, 16> clip{}; };
    std::map<std::uint32_t, Scene> scenes_;                    // program -> position attribute and its matrix
    struct Pointer { std::uint32_t size{}, type{}, stride{}, offset{}, buffer{}; bool normalized{}; };
    std::map<std::uint32_t, Pointer> pointers_;                // attribute index -> its buffer source (buffer 0: client)
    std::uint32_t array_buffer_{};
    std::map<std::uint32_t, std::vector<std::byte>> buffers_;  // small array buffers' contents, for positions
    std::map<std::uint32_t, std::array<float, 2>> sent_;       // program -> transform last set
    std::set<std::uint32_t> fragment_shaders_;
    std::map<std::uint32_t, std::int32_t> blur_locations_;     // program -> blur uniform location (-1: none)
    std::map<std::uint32_t, std::array<float, 2>> blur_sent_;  // program -> blur value last set
    // Textures: the guest's binding per unit, and the guest's read-backs of its screen with the margins' pixels.
    std::uint32_t active_unit_{};
    std::uint32_t unpack_alignment_{4};
    std::array<std::uint32_t, 8> bound_{};
    std::map<std::uint32_t, std::uint32_t> heights_;            // guest texture -> level 0 height
    struct Read { std::uint32_t width{}, height{}; std::vector<std::byte> guest, left, right; };  // RGBA rows, bottom first
    Read last_read_;
    struct Capture { std::uint32_t left{}, right{}; };          // host textures holding the margins (0: none)
    std::map<std::uint32_t, Capture> captures_;                 // guest texture -> its margins
    std::uint32_t next_texture_{0xFFF00000};                    // ids for the host's own textures
};
}
