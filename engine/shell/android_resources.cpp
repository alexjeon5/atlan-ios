// SPDX-License-Identifier: GPL-2.0-or-later
#include "shell/android_resources.hpp"
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace atlan::shell::android {
namespace {
constexpr std::uint16_t string_pool_type = 0x0001, table_type = 0x0002, xml_type = 0x0003;
constexpr std::uint16_t xml_start_namespace = 0x0100, xml_start_element = 0x0102, xml_end_element = 0x0103;
constexpr std::uint16_t xml_resource_map = 0x0180;
constexpr std::uint16_t package_type = 0x0200, type_type = 0x0201;
constexpr std::uint32_t no_entry = 0xffffffff;
constexpr std::uint16_t complex_flag = 0x0001;
constexpr std::uint32_t utf8_flag = 1u << 8;
constexpr std::uint8_t sparse_flag = 0x01;
constexpr std::uint16_t any_density = 0xffff;

[[noreturn]] void fail(const std::string& what) { throw std::runtime_error(what); }

class Reader {
public:
    explicit Reader(std::span<const std::byte> data) : data_(data) {}
    [[nodiscard]] std::size_t size() const { return data_.size(); }
    std::uint8_t u8(std::size_t at) const { check(at, 1); return std::to_integer<std::uint8_t>(data_[at]); }
    std::uint16_t u16(std::size_t at) const { check(at, 2); return static_cast<std::uint16_t>(u8(at) | u8(at + 1) << 8); }
    std::uint32_t u32(std::size_t at) const { check(at, 4); return u16(at) | static_cast<std::uint32_t>(u16(at + 2)) << 16; }
    Reader sub(std::size_t at, std::size_t length) const { check(at, length); return Reader(data_.subspan(at, length)); }

private:
    void check(std::size_t at, std::size_t length) const {
        if (at > data_.size() || length > data_.size() - at) fail("resource data is truncated");
    }
    std::span<const std::byte> data_;
};

void append_utf8(std::string& out, std::uint32_t code) {
    if (code < 0x80) out += static_cast<char>(code);
    else if (code < 0x800) { out += static_cast<char>(0xc0 | code >> 6); out += static_cast<char>(0x80 | (code & 0x3f)); }
    else if (code < 0x10000) {
        out += static_cast<char>(0xe0 | code >> 12);
        out += static_cast<char>(0x80 | (code >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    } else {
        out += static_cast<char>(0xf0 | code >> 18);
        out += static_cast<char>(0x80 | (code >> 12 & 0x3f));
        out += static_cast<char>(0x80 | (code >> 6 & 0x3f));
        out += static_cast<char>(0x80 | (code & 0x3f));
    }
}

// ResStringPool: every string as UTF-8.
std::vector<std::string> string_pool(const Reader& chunk) {
    const std::uint32_t count = chunk.u32(8), flags = chunk.u32(16), strings_start = chunk.u32(20);
    const std::uint16_t header = chunk.u16(2);
    std::vector<std::string> strings;
    strings.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::size_t at = strings_start + chunk.u32(header + 4u * i);
        std::string text;
        if (flags & utf8_flag) {
            // Character count, then byte count; each is one byte, or two with the high bit set.
            auto length = [&] {
                std::size_t n = chunk.u8(at++);
                if (n & 0x80) n = (n & 0x7f) << 8 | chunk.u8(at++);
                return n;
            };
            (void)length();
            const std::size_t bytes = length();
            const Reader body = chunk.sub(at, bytes);
            for (std::size_t b = 0; b < bytes; ++b) text += static_cast<char>(body.u8(b));
        } else {
            std::size_t n = chunk.u16(at);
            at += 2;
            if (n & 0x8000) { n = (n & 0x7fff) << 16 | chunk.u16(at); at += 2; }
            for (std::size_t c = 0; c < n; ++c) {
                std::uint32_t unit = chunk.u16(at + 2 * c);
                if (unit >= 0xd800 && unit < 0xdc00 && c + 1 < n) {
                    const std::uint32_t low = chunk.u16(at + 2 * (c + 1));
                    if (low >= 0xdc00 && low < 0xe000) { unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00); ++c; }
                }
                append_utf8(text, unit);
            }
        }
        strings.push_back(std::move(text));
    }
    return strings;
}

Value read_value(const Reader& data, std::size_t at, const std::vector<std::string>& strings) {
    Value value;
    value.type = static_cast<ValueType>(data.u8(at + 3));
    value.data = data.u32(at + 4);
    if (value.type == ValueType::string && value.data < strings.size()) value.string = strings[value.data];
    return value;
}
}

float dimension(std::uint32_t data, Unit& unit) {
    static constexpr float radix[4] = {1.0f, 1.0f / (1 << 7), 1.0f / (1 << 15), 1.0f / (1 << 23)};
    unit = static_cast<Unit>(data & 0xf);
    const auto mantissa = static_cast<std::int32_t>(data & 0xffffff00) >> 8;
    return static_cast<float>(mantissa) * radix[(data >> 4) & 3];
}

float floating(std::uint32_t data) { return std::bit_cast<float>(data); }

std::uint32_t argb(const Value& value) {
    const std::uint32_t d = value.data;
    switch (value.type) {
    case ValueType::color_argb8: return d;
    case ValueType::color_rgb8: return 0xff000000 | d;
    case ValueType::color_argb4:
    case ValueType::color_rgb4: {
        const auto nibble = [&](int shift) { const std::uint32_t n = d >> shift & 0xf; return n << 4 | n; };
        const std::uint32_t a = value.type == ValueType::color_rgb4 ? 0xff : nibble(12);
        return a << 24 | nibble(8) << 16 | nibble(4) << 8 | nibble(0);
    }
    default: return d;
    }
}

ResourceTable ResourceTable::parse(std::span<const std::byte> arsc) {
    const Reader file(arsc);
    if (file.u16(0) != table_type) fail("not a resource table");
    ResourceTable table;
    std::vector<std::string> values;  // the global string pool
    std::size_t at = file.u16(2);
    while (at + 8 <= file.size()) {
        const std::uint16_t type = file.u16(at);
        const std::uint32_t size = file.u32(at + 4);
        if (size < 8) fail("resource table has a damaged chunk");
        const Reader chunk = file.sub(at, size);
        if (type == string_pool_type) values = string_pool(chunk);
        if (type == package_type) {
            const std::uint32_t package_id = chunk.u32(8);
            std::vector<std::string> type_names, key_names;
            if (chunk.u32(268) != 0) type_names = string_pool(chunk.sub(chunk.u32(268), chunk.u32(chunk.u32(268) + 4)));
            if (chunk.u32(276) != 0) key_names = string_pool(chunk.sub(chunk.u32(276), chunk.u32(chunk.u32(276) + 4)));
            std::size_t inner = chunk.u16(2);
            while (inner + 8 <= chunk.size()) {
                const std::uint16_t inner_type = chunk.u16(inner);
                const std::uint32_t inner_size = chunk.u32(inner + 4);
                if (inner_size < 8) fail("resource package has a damaged chunk");
                if (inner_type == type_type) {
                    const Reader t = chunk.sub(inner, inner_size);
                    const std::uint8_t type_id = t.u8(8), flags = t.u8(9);
                    const std::uint32_t count = t.u32(12), entries_start = t.u32(16);
                    // ResTable_config: size, imsi (mcc, mnc), locale, screenType (orientation, touchscreen, density),
                    // input, screenSize, version (sdk, minor), screenConfig (layout, uiMode, smallest width),
                    // screenSizeDp (width, height), ...
                    const std::size_t config = 20;
                    const std::uint32_t config_size = t.u32(config);
                    auto field = [&](std::size_t offset, std::size_t bytes) -> std::uint32_t {
                        if (offset + bytes > config_size) return 0;
                        return bytes == 1 ? t.u8(config + offset) : bytes == 2 ? t.u16(config + offset) : t.u32(config + offset);
                    };
                    Config c;
                    c.density = static_cast<std::uint16_t>(field(14, 2));
                    c.sdk = static_cast<std::uint16_t>(field(24, 2));
                    c.width_dp = static_cast<std::uint16_t>(field(32, 2));
                    c.height_dp = static_cast<std::uint16_t>(field(34, 2));
                    c.other = field(4, 4) != 0 || field(8, 4) != 0 || field(12, 1) != 0 || field(13, 1) != 0 || field(16, 4) != 0 ||
                              field(20, 4) != 0 || field(28, 1) != 0 || field(29, 1) != 0 || field(30, 2) != 0;
                    const std::uint16_t header = t.u16(2);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        std::uint32_t index = i, offset;
                        if (flags & sparse_flag) {
                            index = t.u16(header + 4u * i);
                            offset = t.u16(header + 4u * i + 2) * 4u;
                        } else {
                            offset = t.u32(header + 4u * i);
                            if (offset == no_entry) continue;
                        }
                        const std::size_t e = entries_start + offset;
                        Entry entry;
                        const std::uint16_t entry_size = t.u16(e), entry_flags = t.u16(e + 2);
                        const std::uint32_t key = t.u32(e + 4);
                        if (key < key_names.size()) entry.key = key_names[key];
                        if (entry_flags & complex_flag) {
                            entry.complex = true;
                            entry.parent = t.u32(e + 8);
                            const std::uint32_t pairs = t.u32(e + 12);
                            for (std::uint32_t p = 0; p < pairs; ++p) {
                                const std::size_t item = e + entry_size + 12u * p;
                                entry.map.emplace_back(t.u32(item), read_value(t, item + 4, values));
                            }
                        } else {
                            entry.value = read_value(t, e + entry_size, values);
                        }
                        const std::uint32_t id = package_id << 24 | static_cast<std::uint32_t>(type_id) << 16 | index;
                        if (type_id >= 1 && type_id <= type_names.size())
                            table.names_[id] = type_names[type_id - 1] + "/" + entry.key;
                        table.entries_[id].push_back({c, std::move(entry)});
                    }
                }
                inner += inner_size;
            }
        }
        at += size;
    }
    return table;
}

const ResourceTable::Candidate* ResourceTable::best(std::uint32_t id, const Device& device) const {
    const auto found = entries_.find(id);
    if (found == entries_.end()) return nullptr;
    const Candidate* chosen = nullptr;
    // Density distance: an exact (or any-density) entry first, then the nearest higher one, then the nearest lower one.
    auto density_rank = [&](std::uint16_t density) -> int {
        if (density == any_density) return 0;
        const int d = density == 0 ? 160 : density;
        if (d == device.density) return density == 0 ? 1 : 0;
        return d > device.density ? 10000 + (d - device.density) : 20000 + (device.density - d);
    };
    // Qualifiers in the platform's order of precedence: available width, available height, density, SDK level.
    auto better = [&](const Config& a, const Config& b) {
        if (a.width_dp != b.width_dp) return a.width_dp > b.width_dp;
        if (a.height_dp != b.height_dp) return a.height_dp > b.height_dp;
        if (density_rank(a.density) != density_rank(b.density)) return density_rank(a.density) < density_rank(b.density);
        return a.sdk > b.sdk;
    };
    for (const auto& candidate : found->second) {
        const Config& c = candidate.config;
        if (c.other || c.sdk > device.sdk || c.width_dp > device.width_dp || c.height_dp > device.height_dp) continue;
        if (!chosen || better(c, chosen->config)) chosen = &candidate;
    }
    return chosen;
}

const ResourceTable::Entry* ResourceTable::find(std::uint32_t id, const Device& device) const {
    const auto* candidate = best(id, device);
    return candidate ? &candidate->entry : nullptr;
}

std::uint16_t ResourceTable::density_of(std::uint32_t id, const Device& device) const {
    const auto* candidate = best(id, device);
    return candidate ? candidate->config.density : 0;
}

Value ResourceTable::resolve(Value value, const Device& device) const {
    for (int depth = 0; depth < 8 && value.type == ValueType::reference && value.data != 0; ++depth) {
        const auto* entry = find(value.data, device);
        if (!entry || entry->complex) break;
        value = entry->value;
    }
    return value;
}

std::optional<std::string> ResourceTable::name(std::uint32_t id) const {
    const auto found = names_.find(id);
    if (found == names_.end()) return std::nullopt;
    return found->second;
}

std::optional<std::uint32_t> ResourceTable::id(std::string_view type_and_name) const {
    for (const auto& [id, name] : names_)
        if (name == type_and_name) return id;
    return std::nullopt;
}

const XmlAttribute* XmlElement::attribute(std::string_view local_name) const {
    static constexpr std::string_view android_ns = "http://schemas.android.com/apk/res/android";
    const XmlAttribute* any = nullptr;
    for (const auto& a : attributes) {
        if (a.name != local_name) continue;
        if (a.ns == android_ns) return &a;
        if (!any) any = &a;
    }
    return any;
}

XmlElement parse_xml(std::span<const std::byte> xml) {
    const Reader file(xml);
    if (file.u16(0) != xml_type) fail("not a binary XML file");
    std::vector<std::string> strings;
    std::vector<std::uint32_t> resource_ids;
    std::vector<XmlElement> stack;
    std::optional<XmlElement> root;
    auto text = [&](std::uint32_t index) { return index < strings.size() ? strings[index] : std::string(); };
    std::size_t at = file.u16(2);
    while (at + 8 <= file.size()) {
        const std::uint16_t type = file.u16(at);
        const std::uint32_t size = file.u32(at + 4);
        if (size < 8) fail("binary XML has a damaged chunk");
        const Reader chunk = file.sub(at, size);
        if (type == string_pool_type) strings = string_pool(chunk);
        else if (type == xml_resource_map)
            for (std::size_t i = 8; i + 4 <= size; i += 4) resource_ids.push_back(chunk.u32(i));
        else if (type == xml_start_element) {
            // ResXMLTree_node (16 bytes), then ns, name, attributeStart, attributeSize, attributeCount, ...
            const std::size_t ext = chunk.u16(2);
            XmlElement element;
            element.ns = chunk.u32(ext) == no_entry ? "" : text(chunk.u32(ext));
            element.name = text(chunk.u32(ext + 4));
            const std::uint16_t attribute_start = chunk.u16(ext + 8), attribute_size = chunk.u16(ext + 10);
            const std::uint16_t attribute_count = chunk.u16(ext + 12);
            for (std::uint16_t i = 0; i < attribute_count; ++i) {
                const std::size_t a = ext + attribute_start + static_cast<std::size_t>(i) * attribute_size;
                XmlAttribute attribute;
                const std::uint32_t ns = chunk.u32(a), name = chunk.u32(a + 4), raw = chunk.u32(a + 8);
                attribute.ns = ns == no_entry ? "" : text(ns);
                attribute.name = text(name);
                if (name < resource_ids.size()) attribute.resource_id = resource_ids[name];
                if (raw != no_entry) attribute.raw = text(raw);
                attribute.value = read_value(chunk, a + 12, strings);
                element.attributes.push_back(std::move(attribute));
            }
            stack.push_back(std::move(element));
        } else if (type == xml_end_element) {
            if (stack.empty()) fail("binary XML closes an element it never opened");
            XmlElement element = std::move(stack.back());
            stack.pop_back();
            if (stack.empty()) root = std::move(element);
            else stack.back().children.push_back(std::move(element));
        }
        (void)xml_start_namespace;
        at += size;
    }
    if (!root) fail("binary XML has no element");
    return std::move(*root);
}
}
