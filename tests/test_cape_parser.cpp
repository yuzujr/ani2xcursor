#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "cape_parser.h"
#include "cli.h"
#include "converter.h"
#include "path_utils.h"
#include "xcursor_writer.h"

namespace {

void require(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

uint32_t crc32_bytes(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & (-(crc & 1u)));
        }
    }
    return ~crc;
}

uint32_t adler32_bytes(const uint8_t* data, size_t len) {
    uint32_t a = 1;
    uint32_t b = 0;
    for (size_t i = 0; i < len; ++i) {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16) | a;
}

void push_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

void push_png_chunk(std::vector<uint8_t>& png, const char type[4],
                    const std::vector<uint8_t>& payload) {
    push_be32(png, static_cast<uint32_t>(payload.size()));
    size_t start = png.size();
    png.insert(png.end(), type, type + 4);
    png.insert(png.end(), payload.begin(), payload.end());
    uint32_t crc = crc32_bytes(png.data() + start, 4 + payload.size());
    push_be32(png, crc);
}

// Build a tiny valid uncompressed RGBA PNG of (w x h) filled per-row.
std::vector<uint8_t> make_rgba_png(uint32_t w, uint32_t h, uint8_t top_r, uint8_t bot_r) {
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};

    std::vector<uint8_t> ihdr;
    push_be32(ihdr, w);
    push_be32(ihdr, h);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA
    push_png_chunk(png, "IHDR", ihdr);

    std::vector<uint8_t> raw;
    for (uint32_t y = 0; y < h; ++y) {
        raw.push_back(0);  // filter type None
        uint8_t r = (y < h / 2) ? top_r : bot_r;
        for (uint32_t x = 0; x < w; ++x) {
            raw.insert(raw.end(), {r, 40, 90, 255});
        }
    }

    // Wrap raw in an uncompressed zlib stream (CMF=0x78, FLG=0x01, BFINAL=1, BTYPE=00)
    std::vector<uint8_t> z = {0x78, 0x01, 0x01};
    uint16_t len = static_cast<uint16_t>(raw.size());
    uint16_t nlen = static_cast<uint16_t>(~len);
    z.push_back(static_cast<uint8_t>(len & 0xFF));
    z.push_back(static_cast<uint8_t>(len >> 8));
    z.push_back(static_cast<uint8_t>(nlen & 0xFF));
    z.push_back(static_cast<uint8_t>(nlen >> 8));
    z.insert(z.end(), raw.begin(), raw.end());
    push_be32(z, adler32_bytes(raw.data(), raw.size()));
    push_png_chunk(png, "IDAT", z);

    push_png_chunk(png, "IEND", {});
    return png;
}

std::string encode_base64(const std::vector<uint8_t>& data) {
    static constexpr char kAlpha[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t n = (uint32_t(data[i]) << 16) | (uint32_t(data[i + 1]) << 8) | data[i + 2];
        out.push_back(kAlpha[(n >> 18) & 63]);
        out.push_back(kAlpha[(n >> 12) & 63]);
        out.push_back(kAlpha[(n >> 6) & 63]);
        out.push_back(kAlpha[n & 63]);
        i += 3;
    }
    if (i < data.size()) {
        uint32_t n = uint32_t(data[i]) << 16;
        if (i + 1 < data.size()) n |= uint32_t(data[i + 1]) << 8;
        out.push_back(kAlpha[(n >> 18) & 63]);
        out.push_back(kAlpha[(n >> 12) & 63]);
        out.push_back((i + 1 < data.size()) ? kAlpha[(n >> 6) & 63] : '=');
        out.push_back('=');
    }
    return out;
}

}  // namespace

void test_cape_parser() {
    std::cout
        << "Test: Mousecape .cape XML plist parsing, HiDPI strips, and role deduplication...\n";

    // 2-frame vertical strips: @1x is 2x4 (2 frames of 2x2), @2x is 4x8 (2 frames of 4x4)
    auto strip_1x = encode_base64(make_rgba_png(2, 4, 100, 200));
    auto strip_2x = encode_base64(make_rgba_png(4, 8, 100, 200));
    auto east_1x = encode_base64(make_rgba_png(2, 2, 250, 250));
    auto horz_1x = encode_base64(make_rgba_png(2, 2, 50, 50));

    std::string xml = R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<!-- Mousecape test theme -->
<plist version="1.0">
<dict>
    <key>ThemeName</key>
    <string>Kirby &amp; Friends</string>
    <key>HiDPI</key>
    <true/>
    <key>Cursors</key>
    <dict>
        <key>com.apple.coregraphics.Arrow</key>
        <dict>
            <key>FrameCount</key><integer>2</integer>
            <key>FrameDuration</key><real>0.11</real>
            <key>PointsWide</key><real>2.0</real>
            <key>PointsHigh</key><real>2.0</real>
            <key>HotSpotX</key><real>1.0</real>
            <key>HotSpotY</key><real>1.0</real>
            <key>Representations</key>
            <array>
                <data>)" +
                      strip_1x + R"(</data>
                <data>)" +
                      strip_2x + R"(</data>
            </array>
        </dict>
        <key>com.apple.cursor.18</key>
        <dict>
            <key>FrameCount</key><integer>1</integer>
            <key>FrameDuration</key><real>1.0</real>
            <key>PointsWide</key><real>2.0</real>
            <key>PointsHigh</key><real>2.0</real>
            <key>HotSpotX</key><real>0.0</real>
            <key>HotSpotY</key><real>0.0</real>
            <key>Representations</key>
            <array><data>)" +
                      east_1x + R"(</data></array>
        </dict>
        <key>com.apple.cursor.19</key>
        <dict>
            <key>FrameCount</key><integer>1</integer>
            <key>FrameDuration</key><real>1.0</real>
            <key>PointsWide</key><real>2.0</real>
            <key>PointsHigh</key><real>2.0</real>
            <key>HotSpotX</key><real>0.0</real>
            <key>HotSpotY</key><real>0.0</real>
            <key>Representations</key>
            <array><data>)" +
                      horz_1x + R"(</data></array>
        </dict>
        <key>com.apple.cursor.21</key>
        <dict>
            <key>FrameCount</key><integer>1</integer>
            <key>FrameDuration</key><real>1.0</real>
            <key>PointsWide</key><real>2.0</real>
            <key>PointsHigh</key><real>2.0</real>
            <key>HotSpotX</key><real>0.0</real>
            <key>HotSpotY</key><real>0.0</real>
            <key>Representations</key>
            <array><data>)" +
                      horz_1x + R"(</data></array>
        </dict>
        <key>com.apple.cursor.22</key>
        <dict>
            <key>FrameCount</key><integer>1</integer>
            <key>FrameDuration</key><real>1.0</real>
            <key>PointsWide</key><real>2.0</real>
            <key>PointsHigh</key><real>2.0</real>
            <key>HotSpotX</key><real>0.0</real>
            <key>HotSpotY</key><real>0.0</real>
            <key>Representations</key>
            <array><data>)" +
                      horz_1x + R"(</data></array>
        </dict>
    </dict>
</dict>
</plist>)";

    require(ani2xcursor::CapeParser::looks_like_cape(xml), "looks_like_cape failed");
    auto theme = ani2xcursor::CapeParser::parse_string(xml);
    require(theme.theme_name == "Kirby & Friends", "XML entity unescaping failed in ThemeName");

    // north_resize (21) is identical to vert (22), so it should collapse -> 4 cursors total:
    // east_resize (distinct from horz), pointer, horz, vert.
    require(theme.cursors.size() == 4, "Expected 4 deduplicated cursors");
    require(theme.cursors[0].role == "east_resize",
            "Fine-grained east_resize must emit before horz");

    const ani2xcursor::CapeCursor* arrow = nullptr;
    for (const auto& c : theme.cursors) {
        if (c.role == "pointer") arrow = &c;
    }
    require(arrow != nullptr, "Missing pointer role");
    require(arrow->frames_by_step.size() == 2, "Expected 2 animation frames");
    require(arrow->step_delays_ms[0] == 110, "Expected 110ms delay");
    require(arrow->frames_by_step[0].size() == 2, "Expected @1x and @2x representations");
    require(arrow->frames_by_step[0][0].width == 2 && arrow->frames_by_step[0][0].hotspot_x == 1,
            "Incorrect @1x dimensions or hotspot");
    require(arrow->frames_by_step[0][1].width == 4 && arrow->frames_by_step[0][1].hotspot_x == 2,
            "Incorrect @2x scaled dimensions or hotspot");
    require(arrow->frames_by_step[0][0].pixels[0] == 100 &&
                arrow->frames_by_step[1][0].pixels[0] == 200,
            "Vertical sprite strip frames were not sliced distinctly");

    // Verify Xcursor output preserves distinct e-resize file while horz creates w-resize symlink
    namespace fs = std::filesystem;
    auto tmp = fs::temp_directory_path() / "ani2xcursor_test_cape_out";
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp);
    try {
        for (const auto& cur : theme.cursors) {
            auto [frames, delays] = ani2xcursor::process_cape_cursor(
                cur, SizeFilter::Specific, {32, 64}, ani2xcursor::Resampling::Nearest);
            auto names = ani2xcursor::XcursorWriter::get_cursor_names(cur.role);
            ani2xcursor::XcursorWriter::write_cursor(frames, delays, tmp / names.primary);
            ani2xcursor::XcursorWriter::create_aliases(tmp, names.primary, names.aliases);
        }
        require(!fs::is_symlink(tmp / "e-resize") && fs::is_regular_file(tmp / "e-resize"),
                "Distinct e-resize cursor was overwritten by horz symlink");
        require(fs::is_symlink(tmp / "right_side") &&
                    fs::read_symlink(tmp / "right_side") == fs::path("e-resize"),
                "right_side should point to distinct e-resize");
        require(fs::is_symlink(tmp / "w-resize") &&
                    fs::read_symlink(tmp / "w-resize") == fs::path("sb_h_double_arrow"),
                "w-resize should still fall back to sb_h_double_arrow");

        // Verify find_cape_file detects renamed .cursor XML plist files and CLI --name works
        std::ofstream(tmp / "custom.cursor") << xml;
        auto found = ani2xcursor::find_cape_file(tmp);
        require(found.has_value() && found->filename() == "custom.cursor",
                "find_cape_file did not detect .cursor plist");

        std::vector<const char*> argv = {"ani2xcursor", "in_dir", "--name", "Kirby"};
        auto parsed_args =
            ani2xcursor::parse_args(static_cast<int>(argv.size()), const_cast<char**>(argv.data()));
        require(parsed_args.theme_name == "Kirby", "--name option was not parsed");

        fs::remove_all(tmp, ec);
    } catch (...) {
        fs::remove_all(tmp, ec);
        throw;
    }

    std::cout << "  PASSED!\n";
}
