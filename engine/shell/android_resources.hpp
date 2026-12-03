// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The compiled resources of an Android package: the resource table (resources.arsc) and binary XML files (layouts,
// drawables, the manifest). Only reading, and only what an app's own screens need: values, files per density and
// SDK level, and element trees. Formats as the Android build tools write them (ResourceTypes.h).
namespace atlan::shell::android {

// Res_value data types.
enum class ValueType : std::uint8_t {
    null = 0x00, reference = 0x01, attribute = 0x02, string = 0x03, floating = 0x04, dimension = 0x05, fraction = 0x06,
    int_dec = 0x10, int_hex = 0x11, boolean = 0x12, color_argb8 = 0x1c, color_rgb8 = 0x1d, color_argb4 = 0x1e,
    color_rgb4 = 0x1f,
};

struct Value {
    ValueType type{ValueType::null};
    std::uint32_t data{};
    std::string string;  // the text of a string value
    [[nodiscard]] bool is_color() const { return type >= ValueType::color_argb8 && type <= ValueType::color_rgb4; }
    [[nodiscard]] bool is_int() const { return type >= ValueType::int_dec && type <= ValueType::color_rgb4; }
};

enum class Unit : std::uint8_t { px = 0, dp = 1, sp = 2, pt = 3, in = 4, mm = 5 };
// A dimension value's number and unit.
float dimension(std::uint32_t data, Unit& unit);
// A float value's number.
float floating(std::uint32_t data);
// ARGB of a colour value (any of the four colour types).
std::uint32_t argb(const Value& value);

// The device a resource is chosen for.
struct Device {
    std::uint16_t density{160};  // dots per inch; 160 is the baseline (1 px = 1 dp)
    std::uint16_t sdk{21};
    std::uint16_t width_dp{800}, height_dp{480};
};

class ResourceTable {
public:
    struct Entry {
        std::string key;
        bool complex{};
        Value value;                                        // a simple entry
        std::uint32_t parent{};                             // a complex entry (style, array, ...)
        std::vector<std::pair<std::uint32_t, Value>> map;
    };
    // Throws std::runtime_error naming what is wrong.
    static ResourceTable parse(std::span<const std::byte> arsc);

    // The entry of a resource id that fits the device best; nullptr when the id has none.
    [[nodiscard]] const Entry* find(std::uint32_t id, const Device& device) const;
    // The density the chosen entry was made for (0: no density qualifier, 0xffff: any density).
    [[nodiscard]] std::uint16_t density_of(std::uint32_t id, const Device& device) const;
    // Follows references (up to a few levels) to a simple value.
    [[nodiscard]] Value resolve(Value value, const Device& device) const;
    // "type/name" of an id, e.g. drawable/background.
    [[nodiscard]] std::optional<std::string> name(std::uint32_t id) const;
    // The id of "type/name".
    [[nodiscard]] std::optional<std::uint32_t> id(std::string_view type_and_name) const;

private:
    struct Config {
        std::uint16_t density{}, sdk{}, width_dp{}, height_dp{};
        bool other{};  // a qualifier this reader does not choose by (language, orientation, ...): never chosen
    };
    struct Candidate {
        Config config;
        Entry entry;
    };
    const Candidate* best(std::uint32_t id, const Device& device) const;
    std::map<std::uint32_t, std::vector<Candidate>> entries_;
    std::map<std::uint32_t, std::string> names_;
};

struct XmlAttribute {
    std::string ns, name;  // namespace URI and local name
    std::uint32_t resource_id{};  // the attribute's own resource id (android:layout_width = 0x010100f4), 0 if none
    std::string raw;       // the original text, when the compiler kept it
    Value value;
};
struct XmlElement {
    std::string ns, name;
    std::vector<XmlAttribute> attributes;
    std::vector<XmlElement> children;
    // The attribute of this local name, preferring the android namespace; nullptr when absent.
    [[nodiscard]] const XmlAttribute* attribute(std::string_view local_name) const;
};
// The root element of a binary XML file. Throws std::runtime_error naming what is wrong.
XmlElement parse_xml(std::span<const std::byte> xml);
}
