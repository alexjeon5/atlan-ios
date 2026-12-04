// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic resource tables and binary XML files: string pools (UTF-8 and UTF-16), entries per density and SDK level,
// references, complex entries, dimensions and colours, and element trees with resource-mapped attributes.
#include "shell/android_resources.hpp"
#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace atlan::shell::android;
using Bytes = std::vector<std::byte>;
unsigned checks{};
void check(bool result, const char* message) {
    ++checks;
    if (!result) throw std::runtime_error(message);
}

void u8(Bytes& b, unsigned v) { b.push_back(static_cast<std::byte>(v & 0xff)); }
void u16(Bytes& b, unsigned v) { u8(b, v); u8(b, v >> 8); }
void u32(Bytes& b, std::uint32_t v) { u16(b, v & 0xffff); u16(b, v >> 16); }
void put32(Bytes& b, std::size_t at, std::uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = static_cast<std::byte>(v >> (8 * i) & 0xff); }
void append(Bytes& b, const Bytes& more) { b.insert(b.end(), more.begin(), more.end()); }
void align4(Bytes& b) { while (b.size() % 4) u8(b, 0); }

Bytes string_pool(const std::vector<std::string>& strings, bool utf8) {
    Bytes data;
    std::vector<std::uint32_t> offsets;
    for (const auto& s : strings) {
        offsets.push_back(static_cast<std::uint32_t>(data.size()));
        if (utf8) {
            u8(data, static_cast<unsigned>(s.size()));  // ASCII test strings: characters = bytes
            u8(data, static_cast<unsigned>(s.size()));
            for (char c : s) u8(data, static_cast<unsigned char>(c));
            u8(data, 0);
        } else {
            u16(data, static_cast<unsigned>(s.size()));
            for (char c : s) u16(data, static_cast<unsigned char>(c));
            u16(data, 0);
        }
    }
    align4(data);
    Bytes chunk;
    const std::uint32_t header = 28, start = header + 4 * static_cast<std::uint32_t>(strings.size());
    u16(chunk, 0x0001); u16(chunk, header); u32(chunk, start + static_cast<std::uint32_t>(data.size()));
    u32(chunk, static_cast<std::uint32_t>(strings.size())); u32(chunk, 0); u32(chunk, utf8 ? 1u << 8 : 0); u32(chunk, start); u32(chunk, 0);
    for (auto o : offsets) u32(chunk, o);
    append(chunk, data);
    return chunk;
}

void value(Bytes& b, ValueType type, std::uint32_t data) { u16(b, 8); u8(b, 0); u8(b, static_cast<unsigned>(type)); u32(b, data); }

// One ResTable_type chunk: entries indexed 0..n-1 (nullptr: no entry), each a simple value or a map.
struct TestEntry { std::uint32_t key; bool complex; ValueType type; std::uint32_t data; std::vector<std::pair<std::uint32_t, std::uint32_t>> map; };
Bytes type_chunk(unsigned type_id, std::uint16_t density, std::uint16_t sdk, std::uint16_t language, const std::vector<const TestEntry*>& entries) {
    Bytes config(64, std::byte{0});
    put32(config, 0, 64);
    config[8] = static_cast<std::byte>(language & 0xff); config[9] = static_cast<std::byte>(language >> 8);
    config[14] = static_cast<std::byte>(density & 0xff); config[15] = static_cast<std::byte>(density >> 8);
    config[24] = static_cast<std::byte>(sdk & 0xff); config[25] = static_cast<std::byte>(sdk >> 8);
    Bytes body;
    std::vector<std::uint32_t> offsets;
    for (const auto* e : entries) {
        if (!e) { offsets.push_back(0xffffffff); continue; }
        offsets.push_back(static_cast<std::uint32_t>(body.size()));
        if (e->complex) {
            u16(body, 16); u16(body, 1); u32(body, e->key); u32(body, 0); u32(body, static_cast<std::uint32_t>(e->map.size()));
            for (auto [name, data] : e->map) { u32(body, name); value(body, ValueType::int_dec, data); }
        } else {
            u16(body, 8); u16(body, 0); u32(body, e->key); value(body, e->type, e->data);
        }
    }
    const std::uint32_t header = 20 + 64, start = header + 4 * static_cast<std::uint32_t>(entries.size());
    Bytes chunk;
    u16(chunk, 0x0201); u16(chunk, header); u32(chunk, start + static_cast<std::uint32_t>(body.size()));
    u8(chunk, type_id); u8(chunk, 0); u16(chunk, 0); u32(chunk, static_cast<std::uint32_t>(entries.size())); u32(chunk, start);
    append(chunk, config);
    for (auto o : offsets) u32(chunk, o);
    append(chunk, body);
    return chunk;
}

Bytes table() {
    // Global values: 0 "res/drawable-mdpi-v4/a.png", 1 "res/drawable-xhdpi-v4/a.png", 2 "Hello", 3 "res/drawable-v21/a.png".
    const Bytes values = string_pool({"res/drawable-mdpi-v4/a.png", "res/drawable-xhdpi-v4/a.png", "Hello", "res/drawable-v21/a.png"}, true);
    const Bytes types = string_pool({"attr", "drawable", "string", "dimen", "color", "style"}, false);
    const Bytes keys = string_pool({"a", "greeting", "alias", "margin", "tint", "theme", "local"}, true);
    // drawable/a (0x7f020000) in mdpi, xhdpi and v21; drawable/alias (0x7f020001) -> drawable/a.
    const TestEntry a_mdpi{0, false, ValueType::string, 0, {}}, a_xhdpi{0, false, ValueType::string, 1, {}}, a_v21{0, false, ValueType::string, 3, {}};
    const TestEntry alias{2, false, ValueType::reference, 0x7f020000, {}};
    const TestEntry greeting{1, false, ValueType::string, 2, {}}, local{6, false, ValueType::string, 2, {}};
    const TestEntry margin{3, false, ValueType::dimension, 0x4301, {}};  // 67dp
    const TestEntry tint{4, false, ValueType::color_rgb4, 0x0f80, {}};    // #f80
    const TestEntry theme{5, true, ValueType::null, 0, {{0x01010098, 7}}};
    Bytes inner;
    append(inner, types);
    append(inner, keys);
    append(inner, type_chunk(2, 160, 4, 0, {&a_mdpi, &alias}));
    append(inner, type_chunk(2, 320, 4, 0, {&a_xhdpi}));
    append(inner, type_chunk(2, 0, 21, 0, {&a_v21}));
    append(inner, type_chunk(3, 0, 0, 0, {&greeting}));
    append(inner, type_chunk(3, 0, 0, 'k' | 'o' << 8, {nullptr, &local}));  // a language qualifier: never chosen here
    append(inner, type_chunk(4, 0, 0, 0, {&margin}));
    append(inner, type_chunk(5, 0, 0, 0, {&tint}));
    append(inner, type_chunk(6, 0, 0, 0, {&theme}));
    const std::uint32_t header = 288;
    Bytes package;
    u16(package, 0x0200); u16(package, header); u32(package, header + static_cast<std::uint32_t>(inner.size()));
    u32(package, 0x7f);
    for (int i = 0; i < 128; ++i) u16(package, 0);
    u32(package, header); u32(package, 6); u32(package, header + static_cast<std::uint32_t>(types.size())); u32(package, 7); u32(package, 0);
    append(package, inner);
    Bytes file;
    u16(file, 0x0002); u16(file, 12); u32(file, 12 + static_cast<std::uint32_t>(values.size() + package.size())); u32(file, 1);
    append(file, values);
    append(file, package);
    return file;
}

Bytes xml() {
    const std::string android = "http://schemas.android.com/apk/res/android";
    // Strings: 0 layout_width, 1 src, 2 text (resource-mapped attribute names first), 3 android ns, 4 FrameLayout,
    // 5 ImageView, 6 TextView, 7 "Hi", 8 android (prefix).
    const Bytes strings = string_pool({"layout_width", "src", "text", android, "FrameLayout", "ImageView", "TextView", "Hi", "android"}, false);
    Bytes file;
    u16(file, 0x0003); u16(file, 8); u32(file, 0);
    append(file, strings);
    u16(file, 0x0180); u16(file, 8); u32(file, 8 + 12); u32(file, 0x010100f4); u32(file, 0x01010119); u32(file, 0x0101014f);
    auto start = [&](std::uint32_t name, std::vector<std::array<std::uint32_t, 4>> attributes) {  // name, raw, type, data
        u16(file, 0x0102); u16(file, 16); u32(file, 16 + 20 + 20 * static_cast<std::uint32_t>(attributes.size())); u32(file, 1); u32(file, 0xffffffff);
        u32(file, 0xffffffff); u32(file, name); u16(file, 20); u16(file, 20); u16(file, static_cast<unsigned>(attributes.size())); u16(file, 0); u16(file, 0); u16(file, 0);
        for (const auto& a : attributes) { u32(file, 3); u32(file, a[0]); u32(file, a[1]); value(file, static_cast<ValueType>(a[2]), a[3]); }
    };
    auto end = [&](std::uint32_t name) { u16(file, 0x0103); u16(file, 16); u32(file, 24); u32(file, 1); u32(file, 0xffffffff); u32(file, 0xffffffff); u32(file, name); };
    start(4, {{{0, 0xffffffff, 0x10, 0xffffffff}}});
    start(5, {{{1, 0xffffffff, 0x01, 0x7f020000}}});
    end(5);
    start(6, {{{2, 7, 0x03, 7}}});
    end(6);
    end(4);
    put32(file, 4, static_cast<std::uint32_t>(file.size()));
    return file;
}

void test_table() {
    const auto bytes = table();
    const auto t = ResourceTable::parse(bytes);
    check(t.name(0x7f020000) == "drawable/a", "an id has its type and key name");
    check(t.id("string/greeting") == 0x7f030000u, "a name has its id");
    Device mdpi;
    mdpi.density = 160; mdpi.sdk = 19;
    Device retina = mdpi;
    retina.density = 320;
    Device lollipop = mdpi;
    lollipop.sdk = 21;
    check(t.find(0x7f020000, mdpi)->value.string == "res/drawable-mdpi-v4/a.png", "the baseline density takes its own file");
    check(t.find(0x7f020000, retina)->value.string == "res/drawable-xhdpi-v4/a.png", "a high density takes its own file");
    check(t.density_of(0x7f020000, retina) == 320, "the chosen file's density is reported");
    Device hdpi = mdpi;
    hdpi.density = 240;
    check(t.find(0x7f020000, hdpi)->value.string == "res/drawable-xhdpi-v4/a.png", "a density without its own file takes the nearest higher one");
    Device big = mdpi;
    big.density = 480;
    check(t.find(0x7f020000, big)->value.string == "res/drawable-xhdpi-v4/a.png", "a density above all files takes the nearest lower one");
    check(t.find(0x7f020000, lollipop)->value.string == "res/drawable-mdpi-v4/a.png", "density is chosen before the SDK level");
    Device lollipop_any = lollipop;
    lollipop_any.density = 0xffff;
    check(t.find(0x7f020000, lollipop_any) != nullptr, "an odd density still finds a file");
    const auto resolved = t.resolve(t.find(0x7f020001, mdpi)->value, mdpi);
    check(resolved.type == ValueType::string && resolved.string == "res/drawable-mdpi-v4/a.png", "a reference resolves to its target");
    check(t.find(0x7f030000, mdpi)->value.string == "Hello", "a string value");
    check(t.find(0x7f030001, mdpi) == nullptr, "an entry only under a language qualifier is not chosen");
    Unit unit{};
    check(dimension(t.find(0x7f040000, mdpi)->value.data, unit) == 67.0f && unit == Unit::dp, "a dimension in dp");
    check(argb(t.find(0x7f050000, mdpi)->value) == 0xffff8800u, "a short colour expands to ARGB");
    const auto* theme = t.find(0x7f060000, mdpi);
    check(theme && theme->complex && theme->map.size() == 1 && theme->map[0].first == 0x01010098 && theme->map[0].second.data == 7,
          "a complex entry keeps its map");
    check(t.find(0x7f099999, mdpi) == nullptr, "an unknown id has no entry");
    float sp = dimension(0x19c00022, unit);
    check(sp == 51.5f && unit == Unit::sp, "a fractional dimension in sp");
    bool threw = false;
    try { (void)ResourceTable::parse(Bytes(4, std::byte{0})); } catch (const std::runtime_error&) { threw = true; }
    check(threw, "a damaged table is refused");
}

void test_xml() {
    const auto root = parse_xml(xml());
    check(root.name == "FrameLayout" && root.children.size() == 2, "the element tree");
    const auto* width = root.attribute("layout_width");
    check(width && width->resource_id == 0x010100f4 && width->value.data == 0xffffffff, "an attribute with its resource id and value");
    const auto& image = root.children[0];
    check(image.name == "ImageView" && image.attribute("src")->value.type == ValueType::reference &&
              image.attribute("src")->value.data == 0x7f020000, "a reference attribute");
    const auto& text = root.children[1];
    check(text.attribute("text")->raw == "Hi" && text.attribute("text")->value.string == "Hi", "a string attribute keeps its text");
    check(text.attribute("missing") == nullptr, "an absent attribute");
    bool threw = false;
    try { (void)parse_xml(table()); } catch (const std::runtime_error&) { threw = true; }
    check(threw, "a resource table is not an XML file");
}
}

int main() {
    try {
        test_table();
        test_xml();
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
    std::cout << "android resource checks passed: " << checks << '\n';
    return 0;
}
