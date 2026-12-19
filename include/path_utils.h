#pragma once

#include <filesystem>
#include <optional>
#include <string>

namespace ani2xcursor {

std::optional<std::filesystem::path> find_file_icase(const std::filesystem::path& dir,
                                                     const std::string& filename);
std::optional<std::filesystem::path> find_inf_file(const std::filesystem::path& dir);
std::optional<std::filesystem::path> find_cape_file(const std::filesystem::path& path);
bool is_ani_file(const std::filesystem::path& path);
bool is_cur_file(const std::filesystem::path& path);
bool is_cape_file(const std::filesystem::path& path);
std::string normalize_relative_path(std::string path);

}  // namespace ani2xcursor
