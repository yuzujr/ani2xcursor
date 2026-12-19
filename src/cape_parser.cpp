#include "cape_parser.h"

#include <libintl.h>
#include <spdlog/fmt/fmt.h>
#include <spdlog/spdlog.h>

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "utils/fs.h"

#ifndef _
#define _(String) gettext(String)
#endif

namespace ani2xcursor {

namespace {

// Minimal DOM node for Apple XML Property Lists.
struct PlistValue {
    enum class Type {
        Dict,
        Array,
        String,
        Integer,
        Real,
        Bool,
        Data,
    };

    Type type = Type::String;
    std::string str_val;
    int64_t int_val = 0;
    double real_val = 0.0;
    bool bool_val = false;
    std::vector<uint8_t> data_val;
    std::vector<PlistValue> array_val;
    std::map<std::string, PlistValue> dict_val;

    [[nodiscard]] const PlistValue* get(const std::string& key) const {
        if (type != Type::Dict) return nullptr;
        auto it = dict_val.find(key);
        return (it != dict_val.end()) ? &it->second : nullptr;
    }

    [[nodiscard]] std::optional<std::string> get_string(const std::string& key) const {
        const auto* v = get(key);
        if (v && v->type == Type::String) return v->str_val;
        return std::nullopt;
    }

    [[nodiscard]] std::optional<double> get_number(const std::string& key) const {
        const auto* v = get(key);
        if (!v) return std::nullopt;
        if (v->type == Type::Real) return v->real_val;
        if (v->type == Type::Integer) return static_cast<double>(v->int_val);
        return std::nullopt;
    }
};

std::string unescape_xml(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '&') {
            auto semi = text.find(';', i + 1);
            if (semi != std::string_view::npos) {
                auto ent = text.substr(i + 1, semi - i - 1);
                if (ent == "amp") {
                    out.push_back('&');
                    i = semi;
                    continue;
                } else if (ent == "lt") {
                    out.push_back('<');
                    i = semi;
                    continue;
                } else if (ent == "gt") {
                    out.push_back('>');
                    i = semi;
                    continue;
                } else if (ent == "quot") {
                    out.push_back('"');
                    i = semi;
                    continue;
                } else if (ent == "apos") {
                    out.push_back('\'');
                    i = semi;
                    continue;
                } else if (!ent.empty() && ent[0] == '#') {
                    uint32_t cp = 0;
                    try {
                        if (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X')) {
                            cp = static_cast<uint32_t>(
                                std::stoul(std::string(ent.substr(2)), nullptr, 16));
                        } else {
                            cp = static_cast<uint32_t>(
                                std::stoul(std::string(ent.substr(1)), nullptr, 10));
                        }
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else if (cp < 0x10000) {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else if (cp <= 0x10FFFF) {
                            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        i = semi;
                        continue;
                    } catch (...) {}
                }
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

class XmlPlistReader {
public:
    explicit XmlPlistReader(std::string_view src) : src_(src) {}

    PlistValue parse_root() {
        while (skip_ws_and_meta()) {
            auto tag = read_open_tag();
            if (tag.name == "plist") {
                if (tag.self_closing) {
                    throw std::runtime_error(_("CAPE: Empty <plist/> element"));
                }
                skip_ws_and_meta();
                PlistValue root = parse_value();
                skip_ws_and_meta();
                expect_close_tag("plist");
                return root;
            }
            throw std::runtime_error(_("CAPE: Expected <plist> root tag"));
        }
        throw std::runtime_error(_("CAPE: No <plist> root found"));
    }

private:
    struct Tag {
        std::string name;
        bool self_closing = false;
        bool closing = false;
    };

    std::string_view src_;
    size_t pos_ = 0;

    bool skip_ws_and_meta() {
        while (pos_ < src_.size()) {
            // Skip UTF-8 BOM if at start
            if (pos_ == 0 && src_.size() >= 3 && static_cast<uint8_t>(src_[0]) == 0xEF &&
                static_cast<uint8_t>(src_[1]) == 0xBB && static_cast<uint8_t>(src_[2]) == 0xBF) {
                pos_ += 3;
                continue;
            }
            if (std::isspace(static_cast<unsigned char>(src_[pos_]))) {
                ++pos_;
                continue;
            }
            if (src_.substr(pos_).starts_with("<!--")) {
                auto end = src_.find("-->", pos_ + 4);
                if (end == std::string_view::npos) {
                    throw std::runtime_error(_("CAPE: Unterminated XML comment"));
                }
                pos_ = end + 3;
                continue;
            }
            if (src_.substr(pos_).starts_with("<?")) {
                auto end = src_.find("?>", pos_ + 2);
                if (end == std::string_view::npos) {
                    throw std::runtime_error(_("CAPE: Unterminated XML processing instruction"));
                }
                pos_ = end + 2;
                continue;
            }
            if (src_.substr(pos_).starts_with("<!DOCTYPE") ||
                src_.substr(pos_).starts_with("<!doctype")) {
                int depth = 1;
                pos_ += 9;
                while (pos_ < src_.size() && depth > 0) {
                    if (src_[pos_] == '<')
                        ++depth;
                    else if (src_[pos_] == '>')
                        --depth;
                    ++pos_;
                }
                continue;
            }
            return true;
        }
        return false;
    }

    Tag read_open_tag() {
        skip_ws_and_meta();
        if (pos_ >= src_.size() || src_[pos_] != '<') {
            throw std::runtime_error(_("CAPE: Expected '<'"));
        }
        auto end = src_.find('>', pos_ + 1);
        if (end == std::string_view::npos) {
            throw std::runtime_error(_("CAPE: Unterminated XML tag"));
        }
        std::string_view raw = src_.substr(pos_ + 1, end - pos_ - 1);
        pos_ = end + 1;

        Tag t;
        if (!raw.empty() && raw.front() == '/') {
            t.closing = true;
            raw.remove_prefix(1);
        }
        if (!raw.empty() && raw.back() == '/') {
            t.self_closing = true;
            raw.remove_suffix(1);
        }
        // Extract tag name before attributes/whitespace
        size_t name_end = 0;
        while (name_end < raw.size() && !std::isspace(static_cast<unsigned char>(raw[name_end]))) {
            ++name_end;
        }
        t.name = std::string(raw.substr(0, name_end));
        return t;
    }

    void expect_close_tag(std::string_view expected) {
        auto t = read_open_tag();
        if (!t.closing || t.name != expected) {
            throw std::runtime_error(_("CAPE: Mismatched closing XML tag"));
        }
    }

    std::string read_text_until_close(std::string_view tag_name) {
        std::string out;
        while (pos_ < src_.size()) {
            if (src_.substr(pos_).starts_with("<![CDATA[")) {
                auto end = src_.find("]]>", pos_ + 9);
                if (end == std::string_view::npos) {
                    throw std::runtime_error(_("CAPE: Unterminated CDATA"));
                }
                out.append(src_.substr(pos_ + 9, end - (pos_ + 9)));
                pos_ = end + 3;
                continue;
            }
            if (src_[pos_] == '<') {
                if (src_.substr(pos_).starts_with("<!--")) {
                    auto end = src_.find("-->", pos_ + 4);
                    if (end == std::string_view::npos) {
                        throw std::runtime_error(_("CAPE: Unterminated XML comment"));
                    }
                    pos_ = end + 3;
                    continue;
                }
                expect_close_tag(tag_name);
                return out;
            }
            auto next_lt = src_.find('<', pos_);
            if (next_lt == std::string_view::npos) {
                throw std::runtime_error(_("CAPE: Unterminated text element"));
            }
            out.append(unescape_xml(src_.substr(pos_, next_lt - pos_)));
            pos_ = next_lt;
        }
        throw std::runtime_error(_("CAPE: Unexpected EOF inside element"));
    }

    PlistValue parse_value() {
        auto tag = read_open_tag();
        if (tag.closing) {
            throw std::runtime_error(_("CAPE: Unexpected closing tag"));
        }

        if (tag.name == "dict") {
            PlistValue val;
            val.type = PlistValue::Type::Dict;
            if (tag.self_closing) return val;

            while (true) {
                skip_ws_and_meta();
                if (pos_ < src_.size() && src_.substr(pos_).starts_with("</dict")) {
                    expect_close_tag("dict");
                    break;
                }
                auto ktag = read_open_tag();
                if (ktag.name != "key" || ktag.closing) {
                    throw std::runtime_error(_("CAPE: Expected <key> inside <dict>"));
                }
                std::string key = ktag.self_closing ? "" : read_text_until_close("key");
                skip_ws_and_meta();
                val.dict_val[std::move(key)] = parse_value();
            }
            return val;
        }

        if (tag.name == "array") {
            PlistValue val;
            val.type = PlistValue::Type::Array;
            if (tag.self_closing) return val;

            while (true) {
                skip_ws_and_meta();
                if (pos_ < src_.size() && src_.substr(pos_).starts_with("</array")) {
                    expect_close_tag("array");
                    break;
                }
                val.array_val.push_back(parse_value());
            }
            return val;
        }

        if (tag.name == "string") {
            PlistValue val;
            val.type = PlistValue::Type::String;
            val.str_val = tag.self_closing ? "" : read_text_until_close("string");
            return val;
        }

        if (tag.name == "integer") {
            PlistValue val;
            val.type = PlistValue::Type::Integer;
            std::string s = tag.self_closing ? "0" : read_text_until_close("integer");
            val.int_val = std::stoll(s);
            return val;
        }

        if (tag.name == "real") {
            PlistValue val;
            val.type = PlistValue::Type::Real;
            std::string s = tag.self_closing ? "0.0" : read_text_until_close("real");
            val.real_val = std::stod(s);
            return val;
        }

        if (tag.name == "true" || tag.name == "false") {
            PlistValue val;
            val.type = PlistValue::Type::Bool;
            val.bool_val = (tag.name == "true");
            if (!tag.self_closing) {
                expect_close_tag(tag.name);
            }
            return val;
        }

        if (tag.name == "data") {
            PlistValue val;
            val.type = PlistValue::Type::Data;
            std::string b64 = tag.self_closing ? "" : read_text_until_close("data");
            val.data_val = CapeParser::decode_base64(b64);
            return val;
        }

        throw std::runtime_error(_("CAPE: Unsupported plist element: ") + tag.name);
    }
};

struct CapeIdMapping {
    const char* cape_id;
    const char* role;
    int priority;        // Higher wins when multiple IDs map to the same role
    const char* parent;  // Optional parent role for byte-identical deduplication
};

// Mousecape identifier -> internal role table (ordered so fine-grained roles emit before parents).
constexpr CapeIdMapping kCapeIdTable[] = {
    // Standard pointers & actions
    {"com.apple.coregraphics.Arrow", "pointer", 100, nullptr},
    {"com.apple.cursor.0", "pointer", 80, nullptr},
    {"com.apple.coregraphics.ArrowS", "pointer", 60, nullptr},

    {"com.apple.cursor.13", "link", 100, nullptr},
    {"com.apple.cursor.2", "link", 80, nullptr},

    {"com.apple.coregraphics.IBeam", "text", 100, nullptr},
    {"com.apple.cursor.1", "text", 80, nullptr},
    {"com.apple.coregraphics.IBeamS", "text", 60, nullptr},
    {"com.apple.coregraphics.IBeamXOR", "text", 40, nullptr},
    {"com.apple.cursor.26", "vertical_text", 100, "text"},

    {"com.apple.coregraphics.Wait", "working", 100, nullptr},
    {"com.apple.cursor.15", "working", 80, nullptr},

    {"com.apple.cursor.4", "busy", 100, nullptr},

    {"com.apple.cursor.7", "precision", 100, nullptr},
    {"com.apple.cursor.8", "precision", 80, nullptr},
    {"com.apple.cursor.20", "cell", 100, "precision"},

    {"com.apple.cursor.3", "unavailable", 100, nullptr},

    {"com.apple.coregraphics.Move", "move", 100, nullptr},
    {"com.apple.cursor.39", "move", 80, nullptr},

    {"com.apple.cursor.40", "help", 100, nullptr},

    // macOS extra semantic cursors
    {"com.apple.coregraphics.ArrowCtx", "context_menu", 100, "pointer"},
    {"com.apple.cursor.24", "context_menu", 80, "pointer"},
    {"com.apple.coregraphics.Alias", "alias", 100, "link"},
    {"com.apple.coregraphics.Copy", "copy", 100, nullptr},
    {"com.apple.cursor.5", "copy", 80, nullptr},
    {"com.apple.cursor.11", "open_hand", 100, "link"},
    {"com.apple.cursor.12", "closed_hand", 100, "move"},
    {"com.apple.cursor.41", "zoom_in", 100, nullptr},
    {"com.apple.cursor.42", "zoom_out", 100, nullptr},

    // Fine-grained directional resizes (deduplicated against their bi-directional parent)
    {"com.apple.cursor.17", "west_resize", 100, "horz"},
    {"com.apple.cursor.27", "west_resize", 80, "horz"},
    {"com.apple.cursor.18", "east_resize", 100, "horz"},
    {"com.apple.cursor.28", "east_resize", 80, "horz"},
    {"com.apple.cursor.19", "horz", 100, nullptr},
    {"com.apple.cursor.38", "horz", 80, nullptr},

    {"com.apple.cursor.21", "north_resize", 100, "vert"},
    {"com.apple.cursor.31", "north_resize", 80, "vert"},
    {"com.apple.cursor.23", "south_resize", 100, "vert"},
    {"com.apple.cursor.32", "south_resize", 80, "vert"},
    {"com.apple.cursor.22", "vert", 100, nullptr},
    {"com.apple.cursor.36", "vert", 80, nullptr},

    {"com.apple.cursor.29", "nw_resize", 100, "dgn1"},
    {"com.apple.cursor.37", "se_resize", 100, "dgn1"},
    {"com.apple.cursor.30", "dgn1", 100, nullptr},

    {"com.apple.cursor.33", "ne_resize", 100, "dgn2"},
    {"com.apple.cursor.35", "sw_resize", 100, "dgn2"},
    {"com.apple.cursor.34", "dgn2", 100, nullptr},
};

std::string sanitize_theme_name(std::string name, std::string_view fallback) {
    for (char& c : name) {
        if (c == '/' || c == '\\' || c == '\0') {
            c = '_';
        }
    }
    // Trim leading/trailing whitespace
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) {
        name.erase(name.begin());
    }
    while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) {
        name.pop_back();
    }
    if (name.empty() || name == "." || name == "..") {
        return std::string(fallback.empty() ? "cursor_theme" : fallback);
    }
    return name;
}

bool same_raw_entry(const PlistValue& a, const PlistValue& b) {
    if (a.get_number("FrameCount").value_or(1.0) != b.get_number("FrameCount").value_or(1.0)) {
        return false;
    }
    if (a.get_number("HotSpotX").value_or(0.0) != b.get_number("HotSpotX").value_or(0.0) ||
        a.get_number("HotSpotY").value_or(0.0) != b.get_number("HotSpotY").value_or(0.0)) {
        return false;
    }
    const auto* ra = a.get("Representations");
    const auto* rb = b.get("Representations");
    if (!ra || !rb || ra->type != PlistValue::Type::Array || rb->type != PlistValue::Type::Array) {
        return false;
    }
    if (ra->array_val.size() != rb->array_val.size()) return false;
    for (size_t i = 0; i < ra->array_val.size(); ++i) {
        if (ra->array_val[i].data_val != rb->array_val[i].data_val) {
            return false;
        }
    }
    return true;
}

CapeCursor decode_cape_entry(const std::string& role, const std::string& cape_id,
                             const PlistValue& entry) {
    int frame_count =
        std::max(1, static_cast<int>(std::lround(entry.get_number("FrameCount").value_or(1.0))));
    double dur_sec = entry.get_number("FrameDuration").value_or(0.1);
    uint32_t delay_ms =
        (frame_count > 1)
            ? std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(dur_sec * 1000.0)))
            : 0;
    double pts_w = entry.get_number("PointsWide").value_or(0.0);
    double pts_h = entry.get_number("PointsHigh").value_or(0.0);
    double hot_x = entry.get_number("HotSpotX").value_or(0.0);
    double hot_y = entry.get_number("HotSpotY").value_or(0.0);

    const auto* reps = entry.get("Representations");
    if (!reps || reps->type != PlistValue::Type::Array || reps->array_val.empty()) {
        throw std::runtime_error(_("CAPE: Missing Representations for ") + cape_id);
    }

    // Decode each representation strip -> [rep][step]
    std::vector<std::vector<CursorImage>> by_rep;
    for (const auto& rep_node : reps->array_val) {
        if (rep_node.type != PlistValue::Type::Data || rep_node.data_val.empty()) {
            continue;
        }
        int w = 0;
        int h = 0;
        int ch = 0;
        unsigned char* rgba = stbi_load_from_memory(
            rep_node.data_val.data(), static_cast<int>(rep_node.data_val.size()), &w, &h, &ch, 4);
        if (!rgba) {
            throw std::runtime_error(_("CAPE: Failed to decode PNG representation in ") + cape_id);
        }
        std::unique_ptr<unsigned char, decltype(&stbi_image_free)> guard(rgba, stbi_image_free);

        if (w <= 0 || h < frame_count) {
            throw std::runtime_error(_("CAPE: Invalid representation dimensions in ") + cape_id);
        }
        int frame_h = h / frame_count;
        double base_w = (pts_w > 0.0) ? pts_w : static_cast<double>(w);
        double base_h = (pts_h > 0.0) ? pts_h : static_cast<double>(frame_h);
        uint16_t scaled_hx = static_cast<uint16_t>(std::clamp(
            std::round(hot_x * static_cast<double>(w) / base_w), 0.0, static_cast<double>(w - 1)));
        uint16_t scaled_hy = static_cast<uint16_t>(
            std::clamp(std::round(hot_y * static_cast<double>(frame_h) / base_h), 0.0,
                       static_cast<double>(frame_h - 1)));

        std::vector<CursorImage> rep_frames;
        rep_frames.reserve(static_cast<size_t>(frame_count));
        size_t frame_bytes = static_cast<size_t>(w) * static_cast<size_t>(frame_h) * 4;
        for (int f = 0; f < frame_count; ++f) {
            CursorImage img;
            img.width = static_cast<uint32_t>(w);
            img.height = static_cast<uint32_t>(frame_h);
            img.hotspot_x = scaled_hx;
            img.hotspot_y = scaled_hy;
            img.pixels.assign(rgba + static_cast<size_t>(f) * frame_bytes,
                              rgba + static_cast<size_t>(f + 1) * frame_bytes);
            rep_frames.push_back(std::move(img));
        }
        by_rep.push_back(std::move(rep_frames));
    }

    if (by_rep.empty()) {
        throw std::runtime_error(_("CAPE: No decodable PNG representations in ") + cape_id);
    }

    // Sort representations ascending by nominal dimension for deterministic rescaling.
    std::sort(by_rep.begin(), by_rep.end(), [](const auto& lhs, const auto& rhs) {
        return std::max(lhs[0].width, lhs[0].height) < std::max(rhs[0].width, rhs[0].height);
    });

    CapeCursor out;
    out.role = role;
    out.cape_id = cape_id;
    out.frames_by_step.resize(static_cast<size_t>(frame_count));
    out.step_delays_ms.assign(static_cast<size_t>(frame_count), delay_ms);
    for (int step = 0; step < frame_count; ++step) {
        out.frames_by_step[static_cast<size_t>(step)].reserve(by_rep.size());
        for (auto& rep_frames : by_rep) {
            out.frames_by_step[static_cast<size_t>(step)].push_back(
                std::move(rep_frames[static_cast<size_t>(step)]));
        }
    }
    return out;
}

}  // namespace

std::vector<uint8_t> CapeParser::decode_base64(std::string_view b64) {
    static constexpr std::array<int8_t, 256> kTable = [] {
        std::array<int8_t, 256> t{};
        t.fill(-1);
        for (int i = 0; i < 26; ++i) {
            t[static_cast<size_t>('A' + i)] = static_cast<int8_t>(i);
            t[static_cast<size_t>('a' + i)] = static_cast<int8_t>(26 + i);
        }
        for (int i = 0; i < 10; ++i) {
            t[static_cast<size_t>('0' + i)] = static_cast<int8_t>(52 + i);
        }
        t[static_cast<size_t>('+')] = 62;
        t[static_cast<size_t>('/')] = 63;
        return t;
    }();

    std::vector<uint8_t> out;
    out.reserve(b64.size() * 3 / 4);

    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char c : b64) {
        if (std::isspace(c)) continue;
        if (c == '=') break;
        int8_t v = kTable[c];
        if (v < 0) {
            throw std::runtime_error(_("CAPE: Invalid Base64 character"));
        }
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
        }
    }
    return out;
}

bool CapeParser::looks_like_cape(std::string_view content) {
    auto head = content.substr(0, std::min<size_t>(content.size(), 1024));
    if (head.find("<plist") == std::string_view::npos &&
        head.find("<!DOCTYPE plist") == std::string_view::npos) {
        return false;
    }
    return content.find("<key>Cursors</key>") != std::string_view::npos;
}

CapeTheme CapeParser::parse(const std::filesystem::path& path) {
    auto content = utils::read_file_string(path);
    std::string stem = path.stem().string();
    return parse_string(content, stem.empty() ? "cursor_theme" : stem);
}

CapeTheme CapeParser::parse_string(std::string_view xml_content, std::string_view fallback_name) {
    XmlPlistReader reader(xml_content);
    PlistValue root = reader.parse_root();
    if (root.type != PlistValue::Type::Dict) {
        throw std::runtime_error(_("CAPE: Root plist value must be a <dict>"));
    }

    const auto* cursors_dict = root.get("Cursors");
    if (!cursors_dict || cursors_dict->type != PlistValue::Type::Dict) {
        throw std::runtime_error(_("CAPE: Missing Cursors dictionary"));
    }

    CapeTheme theme;
    std::string raw_name = root.get_string("ThemeName").value_or("");
    if (raw_name.empty()) {
        if (auto ident = root.get_string("Identifier")) {
            auto dot = ident->rfind('.');
            raw_name = (dot != std::string::npos) ? ident->substr(dot + 1) : *ident;
        }
    }
    theme.theme_name = sanitize_theme_name(std::move(raw_name), fallback_name);

    struct ChosenRole {
        std::string cape_id;
        int priority = -1;
        const char* parent = nullptr;
        const PlistValue* node = nullptr;
    };

    std::map<std::string, ChosenRole> chosen;
    std::vector<std::string> role_order;

    for (const auto& m : kCapeIdTable) {
        const auto* entry = cursors_dict->get(m.cape_id);
        if (!entry || entry->type != PlistValue::Type::Dict) continue;

        auto it = chosen.find(m.role);
        if (it == chosen.end()) {
            role_order.push_back(m.role);
            chosen[m.role] = {m.cape_id, m.priority, m.parent, entry};
        } else if (m.priority > it->second.priority) {
            it->second = {m.cape_id, m.priority, m.parent, entry};
        }
    }

    // Order emission so fine-grained roles (with a parent) come BEFORE their parent role;
    // that way XcursorWriter::create_aliases keeps distinct directional cursors intact.
    std::stable_partition(role_order.begin(), role_order.end(), [&](const std::string& r) {
        return chosen[r].parent != nullptr;
    });

    for (const auto& role : role_order) {
        const auto& sel = chosen[role];
        if (sel.parent != nullptr) {
            auto pit = chosen.find(sel.parent);
            if (pit != chosen.end() && same_raw_entry(*sel.node, *pit->second.node)) {
                spdlog::debug("CAPE: Collapsing identical '{}' ({}) into '{}'", role, sel.cape_id,
                              sel.parent);
                continue;
            }
        }
        theme.cursors.push_back(decode_cape_entry(role, sel.cape_id, *sel.node));
    }

    if (theme.cursors.empty()) {
        throw std::runtime_error(_("CAPE: No recognized cursors found in theme"));
    }

    spdlog::info(spdlog::fmt_lib::runtime(_("CAPE parsed: theme='{}', {} cursors")),
                 theme.theme_name, theme.cursors.size());
    return theme;
}

}  // namespace ani2xcursor
