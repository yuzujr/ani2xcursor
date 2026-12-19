#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "ico_cur_decoder.h"

namespace ani2xcursor {

struct CapeCursor {
    std::string role;
    std::string cape_id;
    // frames_by_step[step][size_rep_idx]
    std::vector<std::vector<CursorImage>> frames_by_step;
    std::vector<uint32_t> step_delays_ms;
};

struct CapeTheme {
    std::string theme_name;
    std::vector<CapeCursor> cursors;
    std::vector<std::string> warnings;
};

class CapeParser {
public:
    // Quick header probe to determine whether bytes look like an Apple XML plist Mousecape file.
    [[nodiscard]] static bool looks_like_cape(std::string_view content);

    // Parse a Mousecape .cape / .cursor XML plist file from disk.
    [[nodiscard]] static CapeTheme parse(const std::filesystem::path& path);

    // Parse a Mousecape .cape / .cursor XML plist from an in-memory string.
    [[nodiscard]] static CapeTheme parse_string(std::string_view xml_content,
                                                std::string_view fallback_name = "cursor_theme");

    // Decode standard Base64 data (ignoring ASCII whitespace).
    [[nodiscard]] static std::vector<uint8_t> decode_base64(std::string_view b64);
};

}  // namespace ani2xcursor
