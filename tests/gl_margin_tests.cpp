// SPDX-License-Identifier: GPL-2.0-or-later
// MarginGlBackend: the shader rewrites, the viewport and uniforms it sends, the margin pixels it keeps for a picture of
// the screen, and that the state machine (the Metal path's translator) accepts the rewritten shaders. Pixels are
// checked in gles-backend and metal-render.
#include "atlan/gl_context.hpp"
#include "atlan/gl_margin.hpp"
#include "gl_driver.hpp"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>

using namespace gltest;
namespace {
int checks = 0;
void check(bool ok, const std::string& what) {
    ++checks;
    if (!ok) { std::cerr << "FAILED: " << what << '\n'; std::exit(1); }
}
std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    check(bool(in), "cannot open " + path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
// Records what reaches the wrapped backend; the margin uniform is at location 7, the blur uniform at 9, a matrix "m"
// at 3, attribute "p" at 0. A read gives pixels whose red is the target column and green the row.
struct Recorder final : GlBackend {
    std::vector<GlCall> calls;
    GlResult execute(const GlCall& c) override {
        calls.push_back(c);
        GlResult r;
        if (c.op == GlOp::get_uniform_location)
            r.value = c.text == MarginGlBackend::uniform_name ? 7 : c.text == MarginGlBackend::blur_name ? 9 : c.text == "m" ? 3 : ~0u;
        if (c.op == GlOp::get_attrib_location) r.value = c.text == "p" ? 0 : ~0u;
        if (c.op == GlOp::read_pixels)
            for (std::uint32_t y = 0; y < c.a[3]; ++y)
                for (std::uint32_t x = 0; x < c.a[2]; ++x)
                    for (int v : {int(c.a[0] + x), int(c.a[1] + y), 0, 255}) r.bytes.push_back(std::byte(v));
        return r;
    }
    std::vector<GlCall> of(GlOp op) const {
        std::vector<GlCall> out;
        for (const auto& c : calls) if (c.op == op) out.push_back(c);
        return out;
    }
};
std::array<float, 2> floats(const GlCall& c) {
    std::array<float, 2> v{};
    std::memcpy(v.data(), c.data.data(), std::min(c.data.size(), sizeof v));
    return v;
}
bool close(float a, float b) { const float d = a - b, tol = 1e-5F * (1 + (a < 0 ? -a : a)); return d < tol && -d < tol; }
}

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "tests/glsl";
    {   // the rewrite
        const std::string plain = "attribute vec4 p;\nvoid main()\n{\n\tgl_Position = p;\n}\n";
        const auto patched = MarginGlBackend::patch_vertex_shader(plain);
        check(patched.find("void atlan_guest_main()") != std::string::npos, "main is renamed");
        check(patched.find("uniform highp vec2 atlan_margin_x;") != std::string::npos, "the host uniform is declared");
        check(patched.rfind("void main()") > patched.find("atlan_guest_main()"), "a new main follows");
        const auto commented = MarginGlBackend::patch_vertex_shader("// void main() here\n/* void main( */ void  main ( void ) { gl_Position = vec4(0.0); }");
        check(commented.find("// void main() here") == 0 && commented.find("void  atlan_guest_main ( void )") != std::string::npos,
              "comments are skipped: " + commented);
        check(MarginGlBackend::patch_vertex_shader("void mainly() {}") == "void mainly() {}", "no main, no change");
        check(MarginGlBackend::patch_vertex_shader(plain + std::string(1, '\0')).find('\0') == std::string::npos,
              "a source's terminator is dropped before the transform is appended");
        const std::string fragment = "precision mediump float;\nuniform sampler2D s_a, s_b;\nvarying vec2 uv;\n"
                                     "void main() { gl_FragColor = texture2D(s_a, uv) + texture2D( s_b , uv * 2.0); }\n";
        const auto blurred = MarginGlBackend::patch_fragment_shader(fragment);
        check(blurred.find("atlan_tex_s_a( uv)") != std::string::npos && blurred.find("atlan_tex_s_b( uv * 2.0)") != std::string::npos,
              "texture reads go through the helpers: " + blurred);
        check(blurred.find("uniform mediump vec2 atlan_margin_blur;") < blurred.find("mediump vec4 atlan_tex_s_a(") &&
              blurred.find("mediump vec4 atlan_tex_s_b(") < blurred.find("void main()"), "the uniform and helpers come before main");
        check(MarginGlBackend::patch_fragment_shader("void main() { gl_FragColor = vec4(1.0); }") ==
              "void main() { gl_FragColor = vec4(1.0); }", "a shader without samplers stays as it is");
    }
    {   // viewport and uniform
        Recorder inner;
        MarginGlBackend margin(inner);
        Driver gl{margin};
        margin.set_layout(800, 60, 0);
        margin.set_scene_names("p", "m");
        const auto prog = gl.program("attribute vec4 p; void main() { gl_Position = p; }", "void main() { gl_FragColor = vec4(1.0); }");
        gl.op(GlOp::use_program, {prog});
        gl.op(GlOp::viewport, {0, 0, 800, 480});
        auto viewports = inner.of(GlOp::viewport);
        check(viewports.size() == 1 && viewports[0].a[0] == 0 && viewports[0].a[2] == 860 && viewports[0].a[3] == 480,
              "a full-surface viewport covers the margin");
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        auto uniforms = inner.of(GlOp::uniform_2fv);
        check(uniforms.size() == 1 && uniforms[0].a[0] == 7, "the transform is set before the draw");
        auto t = floats(uniforms[0]);
        check(close(t[0], 800.0F / 860) && close(t[1], 60.0F / 860), "scale and offset");
        // guest NDC -1 lands on target pixel 60, guest NDC 1 on 860
        check(close((-t[0] + t[1] + 1) / 2 * 860, 60) && close((t[0] + t[1] + 1) / 2 * 860, 860), "guest pixels keep their place");
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        check(inner.of(GlOp::uniform_2fv).size() == 1, "an unchanged transform is not sent again");
        gl.op(GlOp::viewport, {100, 50, 200, 100});
        viewports = inner.of(GlOp::viewport);
        check(viewports.back().a[0] == 160 && viewports.back().a[1] == 50 && viewports.back().a[2] == 200, "an inner viewport only moves");
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        t = floats(inner.of(GlOp::uniform_2fv).back());
        check(t[0] == 1 && t[1] == 0, "and draws untransformed");
        const auto read = gl.op(GlOp::read_pixels, {0, 0, 800, 480, 0x1908, 0x1401});
        (void)read;
        const auto reads = inner.of(GlOp::read_pixels);
        check(reads.size() == 2 && reads[0].a[0] == 60 && reads[0].a[2] == 800, "read-backs shift by the left margin");
        margin.set_layout(800, 0, 60);  // turned over: the margin is on the right
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        viewports = inner.of(GlOp::viewport);
        check(viewports.back().a[0] == 100 && viewports.back().a[2] == 200, "a new layout re-applies the viewport");
        gl.op(GlOp::viewport, {0, 0, 800, 480});
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        t = floats(inner.of(GlOp::uniform_2fv).back());
        check(inner.of(GlOp::viewport).back().a[2] == 860 && close(t[1], -60.0F / 860), "right margin");
        margin.set_layout(800, 0, 0);
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        t = floats(inner.of(GlOp::uniform_2fv).back());
        check(inner.of(GlOp::viewport).back().a[2] == 800 && t == std::array<float, 2>{1, 0}, "no margins: the guest's own viewport");
        const auto relinked = inner.of(GlOp::uniform_2fv).size();
        gl.op(GlOp::link_program, {prog});
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        check(inner.of(GlOp::uniform_2fv).size() == relinked + 1, "a relinked program gets the transform again");
    }
    {   // a draw over the whole width is drawn again into the margin; one touching a single edge is not
        Recorder inner;
        MarginGlBackend margin(inner);
        Driver gl{margin};
        margin.set_layout(800, 60, 0);
        margin.set_scene_names("p", "m");
        const auto prog = gl.program("attribute vec4 p; uniform mat4 m; void main() { gl_Position = m * p; }", "void main() { gl_FragColor = vec4(1.0); }");
        gl.op(GlOp::use_program, {prog});
        gl.matrix4(3, identity());
        gl.op(GlOp::viewport, {0, 0, 800, 480});
        const auto draws = [&] { return inner.of(GlOp::draw_arrays).size(); };
        gl.draw(5, {{0, {2, {-1, -1, -0.5F, -1, -1, 1, -0.5F, 1}}}}, 4);
        check(draws() == 1, "a narrow panel on the left edge is drawn once");
        gl.draw(5, {{0, {2, {-1, 0.8F, 1, 0.8F, -1, 1, 1, 1}}}}, 4);
        check(draws() == 3, "a full-width bar is drawn again for the margin");
        const auto viewports = inner.of(GlOp::viewport);
        check(viewports.size() >= 3 && viewports[viewports.size() - 2].a[0] == 0 && viewports[viewports.size() - 2].a[2] == 60 &&
              viewports.back().a[2] == 860, "into the margin's own viewport, then back");
        const auto transforms = [&] {
            std::vector<GlCall> out;
            for (const auto& c : inner.of(GlOp::uniform_2fv)) if (c.a[0] == 7) out.push_back(c);
            return out;
        };
        const auto margin_t = floats(transforms().back());
        gl.draw(5, {{0, {2, {-1, -1, -0.5F, -1, -1, 1, -0.5F, 1}}}}, 4);
        const auto t = floats(transforms().back());
        check(close(t[0], 800.0F / 860), "the next draw gets the guest transform back");
        // guest pixel 2 (NDC -1 + 4/800) lands on the margin's outer edge, the rest far beyond
        check(close((-1 + 4.0F / 800) * margin_t[0] + margin_t[1], -1) && margin_t[0] > 100, "a column just inside the guest's edge fills the margin");
        gl.draw(5, {{0, {2, {-1, 0.8F, 0.5F, 0.8F, -1, 1, 0.5F, 1}}}}, 4);
        check(draws() == 6, "so is a band along the top from the left edge (a tiled sky)");
        gl.draw(5, {{0, {2, {-1, 0.9F, -0.6F, 0.9F, -1, 1, -0.6F, 1}}}}, 4);
        check(draws() == 7, "but not a small box in the corner");
        gl.draw(5, {{0, {2, {-1, 0.8F, -0.8F, 0.8F, -1, 1, -0.8F, 1}}}}, 4);
        check(draws() == 9, "unless it is the narrow end of that band (a scrolling sky tile)");
        gl.draw(5, {{0, {2, {-1, -1, 0, -1, -1, 1, 0, 1}}}}, 4);
        check(draws() == 11, "a wide picture on the left edge (a junction view) continues over the margin");
        gl.draw(5, {{0, {2, {-3, 0.8F, -0.5F, 0.8F, -3, 1.2F, -0.5F, 1.2F}}}}, 4);
        check(draws() == 12, "geometry reaching past the edge is drawn once, through the widened viewport");
        Recorder bare;
        MarginGlBackend plain(bare);
        Driver g2{plain};
        plain.set_layout(800, 60, 0);
        const auto p2 = g2.program("attribute vec4 p; uniform mat4 m; void main() { gl_Position = m * p; }", "void main() { gl_FragColor = vec4(1.0); }");
        g2.op(GlOp::use_program, {p2});
        g2.op(GlOp::viewport, {0, 0, 800, 480});
        g2.draw(5, {{0, {2, {-1, -1, 1, -1, -1, 1, 1, 1}}}}, 4);
        check(bare.of(GlOp::draw_arrays).size() == 1, "without scene names nothing is drawn twice");
    }
    {   // a picture of the screen: the margin's pixels at the time of the read come back in the margin
        Recorder inner;
        MarginGlBackend margin(inner);
        Driver gl{margin};
        margin.set_layout(8, 2, 0);
        margin.set_scene_names("p", "m");
        const auto prog = gl.program("attribute vec4 p; uniform mat4 m; void main() { gl_Position = m * p; }",
                                     "precision mediump float; uniform sampler2D t; void main() { gl_FragColor = texture2D(t, vec2(0.5)); }");
        gl.op(GlOp::use_program, {prog});
        gl.matrix4(3, identity());
        gl.op(GlOp::viewport, {0, 0, 8, 4});
        const auto read = gl.op(GlOp::read_pixels, {0, 0, 8, 4, 0x1908, 0x1401});
        check(read.bytes.size() == 8 * 4 * 4 && std::to_integer<int>(read.bytes[0]) == 2, "the guest reads its own pixels, after the margin");
        const auto reads = inner.of(GlOp::read_pixels);
        check(reads.size() == 2 && reads[1].a[0] == 0 && reads[1].a[2] == 2, "and the margin is read beside them");
        // The guest drops the alpha and turns the rows over, in a 16 x 8 texture (unpack alignment 1).
        gl.op(GlOp::pixel_store_i, {0x0CF5, 1});
        gl.op(GlOp::bind_texture, {0x0DE1, 5});
        GlCall upload;
        upload.op = GlOp::tex_image_2d;
        upload.a = {0x0DE1, 0, 0x1907, 16, 8, 0, 0x1907, 0x1401};
        upload.data.resize(16 * 8 * 3);
        for (std::uint32_t y = 0; y < 4; ++y)
            for (std::uint32_t x = 0; x < 8; ++x)
                for (int k = 0; k < 3; ++k) upload.data[(y * 16 + x) * 3 + k] = read.bytes[((3 - y) * 8 + x) * 4 + k];
        margin.execute(upload);
        const auto uploads = inner.of(GlOp::tex_image_2d);
        check(uploads.size() == 2 && uploads[1].a[3] == 16 && uploads[1].a[4] == 8, "a host texture of the same size holds the margin");
        // The margin's 2 columns spread over the picture's 8: texel (x, row 0) is margin column x * 2 / 8 of the top
        // row read (green 3), since the guest's rows are turned over.
        check(std::to_integer<int>(uploads[1].data[(0 * 16 + 7) * 4]) == 1 && std::to_integer<int>(uploads[1].data[(0 * 16 + 7) * 4 + 1]) == 3 &&
              std::to_integer<int>(uploads[1].data[(0 * 16 + 0) * 4]) == 0, "spread over the picture's area, the same way up");
        const auto host = inner.of(GlOp::gen_texture).back().id;
        check(host >= 0xFFF00000, "with an id of the host's own");
        const auto draws = [&] { return inner.of(GlOp::draw_arrays).size(); };
        gl.draw(5, {{0, {2, {-1, -1, 1, -1, -1, 1, 1, 1}}}}, 4);
        check(draws() == 2, "drawing the picture draws it into the margin too");
        const auto binds = inner.of(GlOp::bind_texture);
        check(binds.size() >= 2 && binds[binds.size() - 2].a[1] == host && binds.back().a[1] == 5, "with the margin's texture, then the guest's again");
        const auto t = floats(inner.of(GlOp::uniform_2fv).back());
        check(close(-t[0] + t[1], -1) && close(t[0] + t[1], 1), "over exactly the margin");
        GlCall other = upload;
        other.data.assign(other.data.size(), std::byte{9});
        margin.execute(other);
        gl.draw(5, {{0, {2, {-1, -1, 1, -1, -1, 1, 1, 1}}}}, 4);
        check(inner.of(GlOp::delete_texture).size() == 1, "another picture in that texture lets the margin's go");
        check(draws() == 4, "and is continued like any backdrop");
        std::vector<GlCall> blur;
        for (const auto& c : inner.of(GlOp::uniform_2fv)) if (c.a[0] == 9) blur.push_back(c);
        check(blur.size() >= 2 && blur[blur.size() - 2].a[0] == 9 && floats(blur[blur.size() - 2])[0] == 1 && blur.back().a[0] == 9 &&
              floats(blur.back())[0] == 0, "a tall picture is blurred into the margin, and the blur is turned off after");
    }
    {   // the state machine translates rewritten shaders and passes the uniform to the draw
        struct Sink final : GlSink {
            std::vector<GlDraw> draws;
            void clear(const GlClear&) override {}
            void draw(const GlDraw& d) override { draws.push_back(d); }
            void present() override {}
        } sink;
        GlContext context(sink);
        std::vector<std::string> log;
        context.set_log([&](const std::string& s) { log.push_back(s); });
        MarginGlBackend margin(context);
        margin.set_layout(48, 16, 0);
        Driver gl{margin};
        const auto prog = gl.program(slurp(dir + "/scene.vert"), slurp(dir + "/scene.frag"));
        for (const auto& l : log) std::cerr << "log: " << l << '\n';
        check(gl.linked(prog), "a rewritten guest-style shader links");
        gl.op(GlOp::use_program, {prog});
        gl.op(GlOp::viewport, {0, 0, 48, 64});
        gl.op(GlOp::draw_arrays, {4, 0, 3});
        check(sink.draws.size() == 1 && sink.draws[0].state.viewport[2] == 64, "the draw has the widened viewport");
        const auto location = gl.uniform(prog, MarginGlBackend::uniform_name);
        check(location != ~0u, "the margin uniform has a location");
        const auto textured = gl.program(slurp(dir + "/blend.vert"), slurp(dir + "/blend.frag"));
        for (const auto& l : log) std::cerr << "log: " << l << '\n';
        check(gl.linked(textured) && gl.uniform(textured, MarginGlBackend::blur_name) != ~0u, "a rewritten sampling shader links, with the blur uniform");
    }
    std::cout << "gl margin tests passed: " << checks << " checks\n";
}
