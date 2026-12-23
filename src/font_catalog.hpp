#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace mrc {
struct TerminalFontOption {
    std::string name;
    std::filesystem::path path;
};
struct TerminalFontOptions {
    std::vector<TerminalFontOption> fonts;
    std::string warning;
};

bool supported_terminal_font(const std::filesystem::path& path);
TerminalFontOptions terminal_font_options();
}
