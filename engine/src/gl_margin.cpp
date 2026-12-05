// SPDX-License-Identifier: GPL-2.0-or-later
#include "atlan/gl_margin.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <regex>

namespace atlan {
namespace {
constexpr std::uint32_t vertex_shader = 0x8B31, fragment_shader = 0x8B30;
constexpr std::uint32_t texture_2d = 0x0DE1, texture0 = 0x84C0, rgb = 0x1907, rgba = 0x1908, unsigned_byte = 0x1401;
bool word_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }
bool space(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
// GL_BYTE, GL_UNSIGNED_BYTE, GL_SHORT, GL_UNSIGNED_SHORT, GL_FLOAT; 0 for the rest.
std::size_t component_size(std::uint32_t type) {
    switch (type) {
        case 0x1400: case 0x1401: return 1;
        case 0x1402: case 0x1403: return 2;
        case 0x1406: return 4;
    }
    return 0;
}
float component_value(std::uint32_t type, bool normalized, const std::byte* at) {
    switch (type) {
        case 0x1400: { std::int8_t v; std::memcpy(&v, at, 1); return normalized ? std::max(v / 127.0F, -1.0F) : v; }
        case 0x1401: { std::uint8_t v; std::memcpy(&v, at, 1); return normalized ? v / 255.0F : v; }
        case 0x1402: { std::int16_t v; std::memcpy(&v, at, 2); return normalized ? std::max(v / 32767.0F, -1.0F) : v; }
        case 0x1403: { std::uint16_t v; std::memcpy(&v, at, 2); return normalized ? v / 65535.0F : v; }
    }
    float v;
    std::memcpy(&v, at, 4);
    return v;
}
}

std::string MarginGlBackend::patch_vertex_shader(const std::string& text) {
    const std::string source = text.substr(0, text.find('\0'));  // a source handed over with its terminator
    // The first "void main (" outside comments.
    for (std::size_t i = 0; i < source.size();) {
        if (source.compare(i, 2, "//") == 0) { i = source.find('\n', i); if (i == std::string::npos) break; continue; }
        if (source.compare(i, 2, "/*") == 0) { i = source.find("*/", i + 2); if (i == std::string::npos) break; i += 2; continue; }
        const bool at_void = source.compare(i, 4, "void") == 0 && (i == 0 || !word_char(source[i - 1])) &&
                             i + 4 < source.size() && !word_char(source[i + 4]);
        if (!at_void) { ++i; continue; }
        std::size_t name = i + 4;
        while (name < source.size() && space(source[name])) ++name;
        std::size_t paren = name + 4;
        while (paren < source.size() && space(source[paren])) ++paren;
        if (source.compare(name, 4, "main") != 0 || paren >= source.size() || source[paren] != '(') { i += 4; continue; }
        const std::string u = uniform_name;
        return source.substr(0, name) + "atlan_guest_main" + source.substr(name + 4) +
               "\nuniform highp vec2 " + u + ";\n"
               "void main()\n{\n"
               "    atlan_guest_main();\n"
               "    gl_Position.x = gl_Position.x * " + u + ".x + gl_Position.w * " + u + ".y;\n"
               "}\n";
    }
    return source;
}

std::string MarginGlBackend::patch_fragment_shader(const std::string& text) {
    const std::string source = text.substr(0, text.find('\0'));  // a source handed over with its terminator
    // The samplers and where their last declaration ends; the helpers go there, after them and before any function.
    static const std::regex declaration(R"(uniform\s+(?:(?:lowp|mediump|highp)\s+)?sampler2D\s+([^;]+);)");
    std::set<std::string> samplers;
    std::size_t after = std::string::npos;
    for (auto it = std::sregex_iterator(source.begin(), source.end(), declaration); it != std::sregex_iterator(); ++it) {
        std::string names = (*it)[1].str();
        std::size_t start = 0;
        while (start <= names.size()) {
            const std::size_t comma = std::min(names.find(',', start), names.size());
            std::string name = names.substr(start, comma - start);
            name.erase(0, name.find_first_not_of(" \t\r\n"));
            name.erase(std::min(name.find_first_of(" \t\r\n["), name.size()));
            if (!name.empty()) samplers.insert(name);
            start = comma + 1;
        }
        after = static_cast<std::size_t>(it->position(0) + it->length(0));
    }
    if (samplers.empty()) return source;
    // texture2D(s, uv) -> atlan_tex_s(uv) for those samplers.
    static const std::regex call(R"(\btexture2D\s*\(\s*([A-Za-z_]\w*)\s*,)");
    std::string head = source.substr(0, after), tail;
    const std::string rest = source.substr(after);
    std::size_t done = 0;
    for (auto it = std::sregex_iterator(rest.begin(), rest.end(), call); it != std::sregex_iterator(); ++it) {
        if (!samplers.contains((*it)[1].str())) continue;
        tail += rest.substr(done, static_cast<std::size_t>(it->position(0)) - done) + "atlan_tex_" + (*it)[1].str() + "(";
        done = static_cast<std::size_t>(it->position(0) + it->length(0));
    }
    tail += rest.substr(done);
    // Nine taps down the texture's v axis, weights summing to 1; off, the read is the guest's own.
    const std::string u = blur_name;
    std::string helpers = "\nuniform mediump vec2 " + u + ";\n";
    for (const auto& name : samplers) {
        const std::string tap = "texture2D(" + name + ", atlan_uv + vec2(0.0, ";
        helpers += "mediump vec4 atlan_tex_" + name + "(mediump vec2 atlan_uv)\n{\n"
                   "    if (" + u + ".x < 0.5) return texture2D(" + name + ", atlan_uv);\n"
                   "    mediump vec4 atlan_sum = texture2D(" + name + ", atlan_uv) * 0.18;\n";
        const char* weights[] = {"0.15", "0.12", "0.09", "0.05"};
        for (int k = 1; k <= 4; ++k)
            helpers += "    atlan_sum += (" + tap + std::to_string(k) + ".0 * " + u + ".y)) + " + tap + "-" + std::to_string(k) +
                       ".0 * " + u + ".y))) * " + weights[k - 1] + ";\n";
        helpers += "    return atlan_sum;\n}\n";
    }
    return head + helpers + tail;
}

void MarginGlBackend::set_layout(std::uint32_t guest_width, std::uint32_t left, std::uint32_t right) noexcept {
    if (guest_width == 0) return;
    left = std::min<std::uint32_t>(left, 0xFFFF);
    right = std::min<std::uint32_t>(right, 0xFFFF);
    pending_.store((std::uint64_t{guest_width} << 32) | (std::uint64_t{left} << 16) | right, std::memory_order_release);
}

void MarginGlBackend::set_scene_names(std::string position_attribute, std::string clip_matrix) {
    position_name_ = std::move(position_attribute);
    matrix_name_ = std::move(clip_matrix);
}

MarginGlBackend::Extent MarginGlBackend::extent(const GlCall& draw) const {
    const auto scene = scenes_.find(program_);
    if (scene == scenes_.end() || scene->second.position < 0 || !scene->second.has_matrix) return {};
    // The positions: gathered client-side bytes, or a small array buffer this backend has seen uploaded.
    const auto index = static_cast<std::uint32_t>(scene->second.position);
    const std::vector<std::byte>* bytes = nullptr;
    std::uint32_t size = 0, type = 0, stride = 0, offset = 0;
    bool normalized = false;
    for (const auto& a : draw.attribs)
        if (a.index == index) { bytes = &a.bytes; size = a.size; type = a.type; stride = a.stride; normalized = a.normalized; }
    if (!bytes) {
        const auto pointer = pointers_.find(index);
        if (pointer == pointers_.end() || pointer->second.buffer == 0) return {};
        const auto buffer = buffers_.find(pointer->second.buffer);
        if (buffer == buffers_.end()) return {};
        bytes = &buffer->second;
        size = pointer->second.size; type = pointer->second.type; stride = pointer->second.stride; offset = pointer->second.offset;
        normalized = pointer->second.normalized;
    }
    constexpr std::size_t most = 256;  // a backdrop is a few vertices; scene geometry is left alone
    const std::size_t component = component_size(type);
    if (component == 0 || size == 0 || size > 4) return {};
    const std::size_t step = stride ? stride : size * component;
    if (bytes->size() <= offset || (bytes->size() - offset) / step > most) return {};
    const auto& m = scene->second.clip;  // column-major
    bool left = false, right = false, top = false, bottom = false, any = false;
    float low = 2, high = -2, under = 2, over = -2;  // NDC x and y extent
    for (std::size_t at = offset; at + size * component <= bytes->size(); at += step) {
        std::array<float, 4> p{0, 0, 0, 1};
        for (std::uint32_t k = 0; k < size; ++k) p[k] = component_value(type, normalized, bytes->data() + at + k * component);
        const float x = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12] * p[3];
        const float w = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15] * p[3];
        if (!(w > 0)) continue;
        any = true;
        const float y = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13] * p[3];
        const float near = w * 0.001F;
        left = left || x <= -w + near;
        right = right || x >= w - near;
        top = top || y >= w - near;
        bottom = bottom || y <= -w + near;
        low = std::min(low, x / w);
        high = std::max(high, x / w);
        under = std::min(under, y / w);
        over = std::max(over, y / w);
    }
    if (!any) return {};
    return {true, left, right, top, bottom, low, high, under, over};
}

MarginGlBackend::Edges MarginGlBackend::backdrop_edges(const Extent& e) {
    if (!e.known) return {};
    bool left = e.left, right = e.right;
    const bool top = e.top, bottom = e.bottom;
    const float low = e.low, high = e.high, under = e.under, over = e.over;
    // Across the whole width: both sides. From one side, at least a third of the width (a panel or picture there,
    // or a backdrop drawn in tiles), or a band along the top or bottom edge at the height of such a draw seen before
    // (the narrow end of a scrolling tiled sky): that side. Buttons and smaller boxes at an edge: neither.
    // A draw reaching past an edge (scene geometry, or a backdrop wider than the screen) already shows in that
    // margin through the widened viewport; only one ending on the edge is continued.
    left = left && low >= -1.01F;
    right = right && high <= 1.01F;
    if (left && right) return {true, true};
    if (!left && !right) return {};
    const bool band = top != bottom;
    const auto same = [&](const std::pair<float, float>& b) { return std::abs(under - b.first) < 0.002F && std::abs(over - b.second) < 0.002F; };
    const auto seen = band ? std::find_if(bands_.begin(), bands_.end(), same) : bands_.end();
    if (high - low < 2.0F / 3 && seen == bands_.end()) return {};
    if (band) {  // most recent first; a sky band recurs every frame and stays in the list
        if (seen != bands_.end()) bands_.erase(seen);
        bands_.insert(bands_.begin(), {under, over});
        if (bands_.size() > 8) bands_.pop_back();
    }
    return {left, right};
}

void MarginGlBackend::apply_viewport() {
    const auto edge = static_cast<std::int32_t>(width_);
    const std::int32_t grow_left = vx_ <= 0 ? static_cast<std::int32_t>(left_) : 0;
    const std::int32_t grow_right = width_ != 0 && vx_ + vw_ >= edge ? static_cast<std::int32_t>(right_) : 0;
    const std::int32_t x = vx_ + static_cast<std::int32_t>(left_) - grow_left;
    const std::int32_t width = vw_ + grow_left + grow_right;
    set_inner_viewport(x, width);
    // Guest NDC x lands on pixel vx + left + (x + 1) / 2 * vw inside the widened viewport when
    // x' = x * vw / width + (grow_left - grow_right) / width.
    if (vw_ > 0 && width > 0) {
        transform_ = {static_cast<float>(vw_) / static_cast<float>(width),
                      static_cast<float>(grow_left - grow_right) / static_cast<float>(width)};
    } else {
        transform_ = {1, 0};
    }
    grow_left_ = grow_left;
    grow_right_ = grow_right;
}

void MarginGlBackend::set_inner_viewport(std::int32_t x, std::int32_t width) {
    GlCall call;
    call.op = GlOp::viewport;
    call.a[0] = static_cast<std::uint32_t>(x);
    call.a[1] = static_cast<std::uint32_t>(vy_);
    call.a[2] = static_cast<std::uint32_t>(width);
    call.a[3] = static_cast<std::uint32_t>(vh_);
    inner_.execute(call);
}

void MarginGlBackend::send_transform(const std::array<float, 2>& value) {
    const auto location = locations_.find(program_);
    if (location == locations_.end() || location->second < 0) return;
    const auto sent = sent_.find(program_);
    if (sent != sent_.end() && sent->second == value) return;
    GlCall call;
    call.op = GlOp::uniform_2fv;
    call.a[0] = static_cast<std::uint32_t>(location->second);
    call.a[1] = 1;
    call.data.resize(sizeof value);
    std::memcpy(call.data.data(), value.data(), sizeof value);
    inner_.execute(call);
    sent_[program_] = value;
}

void MarginGlBackend::draw_margin(const GlCall& c, bool left_side, const std::array<float, 2>& transform) {
    if (left_side) set_inner_viewport(vx_ + static_cast<std::int32_t>(left_) - grow_left_, grow_left_);
    else set_inner_viewport(vx_ + static_cast<std::int32_t>(left_) + vw_, grow_right_);
    send_transform(transform);
    inner_.execute(c);
}

void MarginGlBackend::bind(std::uint32_t unit, std::uint32_t texture) {
    if (unit != active_unit_) {
        GlCall active;
        active.op = GlOp::active_texture;
        active.a[0] = texture0 + unit;
        inner_.execute(active);
    }
    GlCall call;
    call.op = GlOp::bind_texture;
    call.a[0] = texture_2d;
    call.a[1] = texture;
    inner_.execute(call);
    if (unit != active_unit_) {
        GlCall back;
        back.op = GlOp::active_texture;
        back.a[0] = texture0 + active_unit_;
        inner_.execute(back);
    }
}

bool MarginGlBackend::draw_capture_margins(const GlCall& c, const Extent& e) {
    std::uint32_t unit = 0;
    while (unit < bound_.size() && !captures_.contains(bound_[unit])) ++unit;
    if (unit == bound_.size()) return false;
    const auto& capture = captures_.at(bound_[unit]);
    // The margin's pixels are a strip fixed to the picture's edge: drawn at the margin's width beside the picture, so
    // they move with it when the guest slides the picture (a screen change); the margin's viewport clips the rest.
    const double half = vw_ / 2.0, centre = vx_ + static_cast<double>(left_) + half;  // target pixel = half * g + centre
    const double low = half * e.low + centre, high = half * e.high + centre, span = high - low;
    if (span < 1) return true;
    for (int side = 0; side < 2; ++side) {
        const bool left_side = side == 0;
        const std::int32_t width = left_side ? grow_left_ : grow_right_;
        const std::uint32_t texture = left_side ? capture.left : capture.right;
        if (width <= 0 || texture == 0) continue;
        const double margin = width;
        const double start = left_side ? vx_ + static_cast<double>(left_) - width : vx_ + static_cast<double>(left_) + vw_;
        const double a = half * margin / span;                                   // strip pixel = a * g + b
        const double b = (left_side ? low - margin : high) + (centre - low) * margin / span;
        bind(unit, texture);
        draw_margin(c, left_side, {static_cast<float>(2 * a / margin), static_cast<float>(2 * (b - start) / margin - 1)});
        bind(unit, bound_[unit]);
    }
    return true;
}

GlResult MarginGlBackend::draw(const GlCall& c) {
    send_transform(transform_);
    auto result = inner_.execute(c);
    if (grow_left_ == 0 && grow_right_ == 0) return result;
    const auto e = extent(c);
    if (!e.known) return result;
    if (draw_capture_margins(c, e)) {
        apply_viewport();
        return result;
    }
    const auto edges = backdrop_edges(e);
    if (!edges.left && !edges.right) return result;
    // Inside a margin's own viewport, guest viewport pixel gx lands on margin pixel (gx - inset) * smear from that
    // edge, so the margin shows the column `inset` pixels in from the edge (a picture's outermost texels are often a
    // light border). A tall picture's column is blurred vertically too, so it reads as a soft continuation.
    const bool tall = e.over - e.under >= 1.0F;
    constexpr float smear = 50;
    const float inset = tall ? 6.0F : 2.0F;
    const float guest = static_cast<float>(vw_);
    if (tall) {
        std::uint32_t height = 0;
        for (auto texture : bound_)
            if (const auto h = heights_.find(texture); texture != 0 && h != heights_.end()) { height = h->second; break; }
        send_blur({1, height ? 8.0F / static_cast<float>(height) : 0.015F});
    }
    if (grow_left_ > 0 && edges.left) {
        const float margin = static_cast<float>(grow_left_);
        const float s = smear * guest / margin;
        draw_margin(c, true, {s, s - 1 - 2 * smear * inset / margin});
    }
    if (grow_right_ > 0 && edges.right) {
        const float margin = static_cast<float>(grow_right_);
        const float s = smear * guest / margin;
        draw_margin(c, false, {s, 1 - s + 2 * smear * inset / margin});
    }
    if (tall) send_blur({0, 0});
    apply_viewport();
    return result;
}

void MarginGlBackend::send_blur(const std::array<float, 2>& value) {
    const auto location = blur_locations_.find(program_);
    if (location == blur_locations_.end() || location->second < 0) return;
    const auto sent = blur_sent_.find(program_);
    if (sent != blur_sent_.end() ? sent->second == value : value[0] == 0) return;  // a fresh program's uniform is 0
    GlCall call;
    call.op = GlOp::uniform_2fv;
    call.a[0] = static_cast<std::uint32_t>(location->second);
    call.a[1] = 1;
    call.data.resize(sizeof value);
    std::memcpy(call.data.data(), value.data(), sizeof value);
    inner_.execute(call);
    blur_sent_[program_] = value;
}

void MarginGlBackend::read_margins(const GlCall& c, const GlResult& guest) {
    // A read of the whole width, as the guest takes a picture of its screen: keep the margins' pixels beside it.
    last_read_ = {};
    if (c.a[0] != 0 || c.a[2] != width_ || c.a[4] != rgba || c.a[5] != unsigned_byte || (left_ == 0 && right_ == 0)) return;
    if (guest.bytes.size() != std::size_t{c.a[2]} * c.a[3] * 4 || c.a[3] == 0) return;
    last_read_.width = c.a[2];
    last_read_.height = c.a[3];
    last_read_.guest = guest.bytes;
    GlCall read = c;
    if (left_ != 0) {
        read.a[0] = 0;
        read.a[2] = left_;
        last_read_.left = inner_.execute(read).bytes;
    }
    if (right_ != 0) {
        read.a[0] = left_ + width_;
        read.a[2] = right_;
        last_read_.right = inner_.execute(read).bytes;
    }
}

void MarginGlBackend::forget_capture(std::uint32_t texture) {
    const auto capture = captures_.find(texture);
    if (capture == captures_.end()) return;
    for (const auto id : {capture->second.left, capture->second.right}) {
        if (id == 0) continue;
        GlCall erase;
        erase.op = GlOp::delete_texture;
        erase.id = id;
        inner_.execute(erase);
    }
    captures_.erase(capture);
}

void MarginGlBackend::match_capture(const GlCall& c) {
    // After the guest's own upload went through: is it the picture it just read back (the same rows, in a texture
    // that may be larger)? Then a host texture of the same size per margin holds that margin's pixels spread over
    // the picture's area, so the guest's texture coordinates find them.
    const std::uint32_t texture = active_unit_ < bound_.size() ? bound_[active_unit_] : 0;
    if (texture == 0) return;
    forget_capture(texture);
    const auto& read = last_read_;
    const std::uint32_t width = c.a[3], height = c.a[4];
    if (read.width == 0 || c.a[0] != texture_2d || c.a[1] != 0 || (c.a[6] != rgba && c.a[6] != rgb) || c.a[7] != unsigned_byte) return;
    // The guest may drop the alpha (an RGB upload) and turn the rows over on the way; upload rows are padded to the
    // unpack alignment.
    const std::size_t pixel = c.a[6] == rgba ? 4 : 3;
    const std::size_t pitch = (std::size_t{width} * pixel + unpack_alignment_ - 1) / unpack_alignment_ * unpack_alignment_;
    if (width < read.width || height < read.height || c.data.size() < pitch * (height - 1) + std::size_t{width} * pixel) return;
    const auto same = [&](bool flipped) {
        for (const std::uint32_t r : {0U, read.height / 4, read.height / 2, read.height - 1}) {
            const std::byte* up = c.data.data() + r * pitch;
            const std::byte* back = read.guest.data() + std::size_t{flipped ? read.height - 1 - r : r} * read.width * 4;
            for (std::uint32_t x = 0; x < read.width; ++x)
                if (std::memcmp(up + x * pixel, back + std::size_t{x} * 4, 3) != 0) return false;
        }
        return true;
    };
    const bool upright = same(false);
    if (!upright && !same(true)) return;
    Capture capture;
    for (int side = 0; side < 2; ++side) {
        const auto& pixels = side == 0 ? read.left : read.right;
        const std::uint32_t margin = side == 0 ? left_ : right_;
        if (margin == 0 || pixels.size() != std::size_t{margin} * read.height * 4) continue;
        std::vector<std::byte> data(std::size_t{width} * height * 4);
        for (std::uint32_t y = 0; y < height; ++y) {
            const std::uint32_t row = std::min(y, read.height - 1);
            const std::uint32_t from_row = upright ? row : read.height - 1 - row;
            for (std::uint32_t x = 0; x < width; ++x) {
                const std::uint32_t from = std::min<std::uint32_t>(std::min(x, read.width - 1) * margin / read.width, margin - 1);
                std::memcpy(data.data() + (std::size_t{y} * width + x) * 4, pixels.data() + (std::size_t{from_row} * margin + from) * 4, 4);
            }
        }
        const std::uint32_t id = next_texture_++;
        GlCall make;
        make.op = GlOp::gen_texture;
        make.id = id;
        inner_.execute(make);
        bind(active_unit_, id);
        GlCall upload;
        upload.op = GlOp::tex_image_2d;
        upload.a = {texture_2d, 0, rgba, width, height, 0, rgba, unsigned_byte};
        upload.data = std::move(data);
        inner_.execute(upload);
        for (const auto& [name, value] : {std::pair{0x2801U, 0x2601U}, {0x2800U, 0x2601U}, {0x2802U, 0x812FU}, {0x2803U, 0x812FU}}) {
            GlCall parameter;  // linear, clamped to the edge
            parameter.op = GlOp::tex_parameter_i;
            parameter.a = {texture_2d, name, value};
            inner_.execute(parameter);
        }
        (side == 0 ? capture.left : capture.right) = id;
    }
    bind(active_unit_, texture);
    if (capture.left || capture.right) captures_[texture] = capture;
}

GlResult MarginGlBackend::execute(const GlCall& c) {
    if (const auto layout = pending_.exchange(0, std::memory_order_acq_rel); layout != 0) {
        width_ = static_cast<std::uint32_t>(layout >> 32);
        left_ = static_cast<std::uint32_t>(layout >> 16) & 0xFFFF;
        right_ = static_cast<std::uint32_t>(layout) & 0xFFFF;
        if (viewport_set_) apply_viewport();
    }
    switch (c.op) {
        case GlOp::create_shader:
            if (c.a[0] == vertex_shader) vertex_shaders_.insert(c.id);
            if (c.a[0] == fragment_shader) fragment_shaders_.insert(c.id);
            break;
        case GlOp::delete_shader:
            vertex_shaders_.erase(c.a[0]);
            fragment_shaders_.erase(c.a[0]);
            break;
        case GlOp::shader_source:
            if (vertex_shaders_.contains(c.a[0]) || fragment_shaders_.contains(c.a[0])) {
                GlCall patched = c;
                patched.text = vertex_shaders_.contains(c.a[0]) ? patch_vertex_shader(c.text) : patch_fragment_shader(c.text);
                return inner_.execute(patched);
            }
            break;
        case GlOp::link_program: {
            auto result = inner_.execute(c);
            GlCall query;
            query.op = GlOp::get_uniform_location;
            query.a[0] = c.a[0];
            query.text = uniform_name;
            locations_[c.a[0]] = static_cast<std::int32_t>(inner_.execute(query).value);
            sent_.erase(c.a[0]);  // linking resets the program's uniforms
            query.text = blur_name;
            blur_locations_[c.a[0]] = static_cast<std::int32_t>(inner_.execute(query).value);
            blur_sent_.erase(c.a[0]);
            query.text = uniform_name;
            Scene scene;
            if (!position_name_.empty() && !matrix_name_.empty()) {
                GlCall attribute;
                attribute.op = GlOp::get_attrib_location;
                attribute.a[0] = c.a[0];
                attribute.text = position_name_;
                scene.position = static_cast<std::int32_t>(inner_.execute(attribute).value);
                query.text = matrix_name_;
                scene.matrix = static_cast<std::int32_t>(inner_.execute(query).value);
            }
            scenes_[c.a[0]] = scene;
            return result;
        }
        case GlOp::delete_program:
            locations_.erase(c.a[0]);
            sent_.erase(c.a[0]);
            blur_locations_.erase(c.a[0]);
            blur_sent_.erase(c.a[0]);
            scenes_.erase(c.a[0]);
            break;
        case GlOp::active_texture: active_unit_ = c.a[0] - texture0; break;
        case GlOp::pixel_store_i:
            if (c.a[0] == 0x0CF5 && (c.a[1] == 1 || c.a[1] == 2 || c.a[1] == 4 || c.a[1] == 8)) unpack_alignment_ = c.a[1];  // GL_UNPACK_ALIGNMENT
            break;
        case GlOp::bind_texture:
            if (c.a[0] == texture_2d && active_unit_ < bound_.size()) bound_[active_unit_] = c.a[1];
            break;
        case GlOp::tex_image_2d: {
            const std::uint32_t texture = active_unit_ < bound_.size() ? bound_[active_unit_] : 0;
            if (c.a[0] == texture_2d && c.a[1] == 0 && texture != 0) heights_[texture] = c.a[4];
            auto result = inner_.execute(c);
            if (c.a[0] == texture_2d && c.a[1] == 0) match_capture(c);
            return result;
        }
        case GlOp::delete_texture:
            forget_capture(c.id);
            heights_.erase(c.id);
            for (auto& b : bound_) if (b == c.id) b = 0;
            break;
        case GlOp::uniform_matrix_4fv:
            if (const auto scene = scenes_.find(program_);
                scene != scenes_.end() && scene->second.matrix >= 0 && c.a[0] == static_cast<std::uint32_t>(scene->second.matrix) &&
                c.a[2] == 0 && c.data.size() >= 64) {
                std::memcpy(scene->second.clip.data(), c.data.data(), 64);
                scene->second.has_matrix = true;
            }
            break;
        case GlOp::use_program: program_ = c.a[0]; break;
        case GlOp::bind_buffer:
            if (c.a[0] == 0x8892) array_buffer_ = c.a[1];  // GL_ARRAY_BUFFER
            break;
        case GlOp::buffer_data:
            if (c.a[0] == 0x8892 && array_buffer_ != 0) {
                if (c.data.size() <= 16384) buffers_[array_buffer_] = c.data;
                else buffers_.erase(array_buffer_);
            }
            break;
        case GlOp::delete_buffer: buffers_.erase(c.id); break;
        case GlOp::vertex_attrib_pointer:
            pointers_[c.a[0]] = {c.a[1], c.a[2], c.a[4], c.a[5], c.a[6], c.a[3] != 0};
            break;
        case GlOp::viewport:
            vx_ = static_cast<std::int32_t>(c.a[0]);
            vy_ = static_cast<std::int32_t>(c.a[1]);
            vw_ = static_cast<std::int32_t>(c.a[2]);
            vh_ = static_cast<std::int32_t>(c.a[3]);
            viewport_set_ = true;
            apply_viewport();
            return {};
        case GlOp::read_pixels: {
            GlCall shifted = c;
            shifted.a[0] = c.a[0] + left_;
            auto result = inner_.execute(shifted);
            read_margins(c, result);
            return result;
        }
        case GlOp::draw_arrays:
        case GlOp::draw_elements: return draw(c);
        default: break;
    }
    return inner_.execute(c);
}
}
