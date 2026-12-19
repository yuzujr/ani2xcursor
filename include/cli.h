#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "resampling.h"
#include "size_filter.h"

#define _(String) gettext(String)

namespace ani2xcursor {

enum class OutputFormat {
    Xcursor,
    Source,
};

struct Args {
    std::filesystem::path input_dir;
    std::filesystem::path output_dir;
    std::string theme_name;
    bool install = false;
    bool verbose = false;
    bool skip_broken = false;
    bool manifest = false;
    bool list_sizes = false;
    bool help = false;
    bool version = false;
    SizeFilter size_filter = SizeFilter::All;
    std::vector<uint32_t> specific_sizes;
    OutputFormat format = OutputFormat::Xcursor;
    Resampling resampling = Resampling::Bilinear;
};

void print_usage(const char* program);
Args parse_args(int argc, char* argv[]);

}  // namespace ani2xcursor
