#include "font_catalog.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <set>
#include <string_view>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mrc {
namespace {
uint16_t be16(const unsigned char* data) {
    return static_cast<uint16_t>((static_cast<uint16_t>(data[0]) << 8) | data[1]);
}
uint32_t be32(const unsigned char* data) {
    return (static_cast<uint32_t>(data[0]) << 24) | (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) | data[3];
}
bool read_at(std::ifstream& file, uint64_t size, uint64_t offset, void* data, size_t count) {
    if (offset > size || count > size - offset) return false;
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset));
    return static_cast<bool>(file.read(static_cast<char*>(data), static_cast<std::streamsize>(count)));
}
std::string path_text(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}
bool font_extension(const std::filesystem::path& path) {
    auto ext = path_text(path.extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return ext == ".ttf" || ext == ".ttc" || ext == ".otf";
}
}

bool supported_terminal_font(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const auto end = file.tellg();
    if (end < 12) return false;
    const auto size = static_cast<uint64_t>(end);
    std::array<unsigned char, 16> header{};
    if (!read_at(file, size, 0, header.data(), 12)) return false;
    uint64_t font_offset = 0;
    if (std::string_view(reinterpret_cast<char*>(header.data()), 4) == "ttcf") {
        if (be32(header.data() + 8) == 0 || !read_at(file, size, 12, header.data(), 4)) return false;
        font_offset = be32(header.data());
        if (!read_at(file, size, font_offset, header.data(), 12)) return false;
    }
    const uint32_t signature = be32(header.data());
    if (signature != 0x00010000 && signature != 0x4f54544f && signature != 0x74727565) return false;
    const uint16_t count = be16(header.data() + 4);
    if (!count || count > 4096 || font_offset + 12 > size ||
        static_cast<uint64_t>(count) * 16 > size - font_offset - 12) return false;
    struct Table { uint32_t offset{}, length{}; };
    Table cmap, head, hhea, hmtx, glyf, loca, cff;
    for (uint16_t i = 0; i < count; ++i) {
        std::array<unsigned char, 16> record{};
        if (!read_at(file, size, font_offset + 12 + static_cast<uint64_t>(i) * 16, record.data(), record.size())) return false;
        const uint32_t offset = be32(record.data() + 8), length = be32(record.data() + 12);
        if (offset > size || length > size - offset) return false;
        const std::string_view tag(reinterpret_cast<char*>(record.data()), 4);
        Table* target = tag == "cmap" ? &cmap : tag == "head" ? &head : tag == "hhea" ? &hhea :
                        tag == "hmtx" ? &hmtx : tag == "glyf" ? &glyf : tag == "loca" ? &loca :
                        tag == "CFF " ? &cff : nullptr;
        if (target) *target = {offset, length};
    }
    if (head.length < 54 || hhea.length < 36 || !hmtx.length || cmap.length < 4 ||
        (!(glyf.length && loca.length) && !cff.length)) return false;
    if (!glyf.length) {
        std::array<unsigned char, 4> cff_header{};
        if (cff.length < cff_header.size() || !read_at(file, size, cff.offset, cff_header.data(), cff_header.size()) ||
            cff_header[0] != 1 || cff_header[2] < 4 || cff_header[2] > cff.length) return false;
    }
    std::array<unsigned char, 8> entry{};
    if (!read_at(file, size, cmap.offset, entry.data(), 4)) return false;
    const uint16_t encodings = be16(entry.data() + 2);
    if (static_cast<uint64_t>(encodings) * 8 > cmap.length - 4) return false;
    uint32_t selected = 0;
    for (uint16_t i = 0; i < encodings; ++i) {
        if (!read_at(file, size, cmap.offset + 4 + static_cast<uint64_t>(i) * 8, entry.data(), entry.size())) return false;
        const auto platform = be16(entry.data()), encoding = be16(entry.data() + 2);
        if (platform == 0 || (platform == 3 && (encoding == 1 || encoding == 10)))
            selected = be32(entry.data() + 4);
    }
    if (!selected || selected > cmap.length - 4 ||
        !read_at(file, size, static_cast<uint64_t>(cmap.offset) + selected, entry.data(), 4)) return false;
    const auto format = be16(entry.data());
    return format == 0 || format == 4 || format == 6 || format == 12 || format == 13;
}

TerminalFontOptions terminal_font_options() {
    TerminalFontOptions result;
#ifdef _WIN32
    struct PathLess {
        bool operator()(const std::wstring& left, const std::wstring& right) const {
            return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
        }
    };
    std::set<std::wstring, PathLess> seen;
    auto add = [&](std::filesystem::path path, std::string name = {}) {
        if (!font_extension(path)) return;
        std::error_code ec;
        path = std::filesystem::weakly_canonical(path, ec);
        if (ec || !std::filesystem::is_regular_file(path, ec) || ec) return;
        if (!seen.insert(path.native()).second || !supported_terminal_font(path)) return;
        if (name.empty() || path.extension() == L".ttc" || path.extension() == L".TTC")
            name = path_text(path.filename());
        result.fonts.push_back({std::move(name), std::move(path)});
    };
    std::array<wchar_t, 32768> windows{};
    const UINT windows_length = GetWindowsDirectoryW(windows.data(), static_cast<UINT>(windows.size()));
    const auto system_dir = windows_length && windows_length < windows.size()
        ? std::filesystem::path(windows.data()) / L"Fonts" : std::filesystem::path{};
    const DWORD env_size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    std::wstring local(env_size, L'\0');
    const DWORD local_length = env_size ? GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), env_size) : 0;
    if (local_length && local_length < env_size) local.resize(local_length); else local.clear();
    const auto user_dir = local.empty() ? std::filesystem::path{} :
                          std::filesystem::path(local) / L"Microsoft" / L"Windows" / L"Fonts";
    auto registry = [&](HKEY root, const std::filesystem::path& default_dir) {
        HKEY key{};
        const LONG opened = RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &key);
        if (opened == ERROR_FILE_NOT_FOUND) return;
        if (opened != ERROR_SUCCESS) { result.warning = "Some installed font registrations could not be read."; return; }
        DWORD names = 0, data_size = 0;
        if (RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                             &names, &data_size, nullptr, nullptr) != ERROR_SUCCESS) {
            result.warning = "Some installed font registrations could not be read.";
            RegCloseKey(key);
            return;
        }
        std::vector<wchar_t> name(static_cast<size_t>(names) + 2), data(static_cast<size_t>(data_size) / sizeof(wchar_t) + 2);
        for (DWORD index = 0;; ++index) {
            DWORD name_length = static_cast<DWORD>(name.size()), bytes = static_cast<DWORD>(data.size() * sizeof(wchar_t)), type = 0;
            const LONG status = RegEnumValueW(key, index, name.data(), &name_length, nullptr, &type,
                                              reinterpret_cast<BYTE*>(data.data()), &bytes);
            if (status == ERROR_NO_MORE_ITEMS) break;
            if (status != ERROR_SUCCESS) { result.warning = "Some installed font registrations could not be read."; continue; }
            if ((type != REG_SZ && type != REG_EXPAND_SZ) || bytes % sizeof(wchar_t) != 0) continue;
            std::wstring value(data.data(), bytes / sizeof(wchar_t));
            while (!value.empty() && value.back() == L'\0') value.pop_back();
            if (value.empty() || value.find(L'\0') != std::wstring::npos) continue;
            if (type == REG_EXPAND_SZ) {
                const DWORD length = ExpandEnvironmentStringsW(value.c_str(), nullptr, 0);
                if (!length) continue;
                std::wstring expanded(length, L'\0');
                if (!ExpandEnvironmentStringsW(value.c_str(), expanded.data(), length)) continue;
                expanded.resize(length - 1);
                value = std::move(expanded);
            }
            std::filesystem::path path(value);
            if (path.is_relative()) {
                auto preferred = default_dir / path;
                std::error_code ec;
                path = std::filesystem::is_regular_file(preferred, ec) ? preferred : system_dir / path;
            }
            std::wstring label(name.data(), name_length);
            for (const std::wstring suffix : {L" (TrueType)", L" (OpenType)"})
                if (label.size() >= suffix.size() && label.compare(label.size() - suffix.size(), suffix.size(), suffix) == 0)
                    label.resize(label.size() - suffix.size());
            add(path, path_text(std::filesystem::path(label)));
        }
        RegCloseKey(key);
    };
    registry(HKEY_CURRENT_USER, user_dir);
    registry(HKEY_LOCAL_MACHINE, system_dir);
    auto directory = [&](const std::filesystem::path& path) {
        if (path.empty()) return;
        std::error_code ec;
        if (!std::filesystem::exists(path, ec)) {
            if (ec) result.warning = "Some font directories could not be read.";
            return;
        }
        std::filesystem::directory_iterator it(path, ec), end;
        if (ec) { result.warning = "Some font directories could not be read."; return; }
        for (; it != end; it.increment(ec)) {
            if (ec) { result.warning = "Some font directories could not be read."; break; }
            add(it->path());
        }
    };
    directory(system_dir);
    directory(user_dir);
    std::sort(result.fonts.begin(), result.fonts.end(), [](const auto& a, const auto& b) {
        return PathLess{}(a.path.filename().native(), b.path.filename().native());
    });
    std::vector<bool> duplicates(result.fonts.size());
    for (size_t i = 0; i < result.fonts.size(); ++i)
        for (size_t j = i + 1; j < result.fonts.size(); ++j)
            if (result.fonts[i].name == result.fonts[j].name) duplicates[i] = duplicates[j] = true;
    for (size_t i = 0; i < result.fonts.size(); ++i)
        if (duplicates[i]) result.fonts[i].name += " (" + path_text(result.fonts[i].path.parent_path()) + ")";
#else
// Scan the platform's system and per-user font directories, mirroring the
// Windows registry scan. The Appearance combo filters by name, so a long list
// stays usable; building it costs ~150 ms on a machine with thousands of
// fonts, and it happens once per popup opening, not per frame.
std::set<std::string> posix_seen;
auto posix_add = [&](const std::filesystem::path& path) {
    std::error_code ec;
    if (!font_extension(path)) return;
    const auto canonical = std::filesystem::canonical(path, ec);
    if (ec || !std::filesystem::is_regular_file(canonical, ec) || ec) return;
    if (!posix_seen.insert(canonical.native()).second || !supported_terminal_font(canonical)) return;
    auto name = path_text(canonical.filename());
    const auto dot = name.find_last_of('.');
    result.fonts.push_back({dot == std::string::npos ? name : name.substr(0, dot), canonical});
};
std::vector<std::filesystem::path> posix_directories;
#ifdef __APPLE__
posix_directories = {
    "/System/Library/Fonts",
    "/Library/Fonts",
};
if (const char* home = std::getenv("HOME"))
    posix_directories.push_back(std::filesystem::path(home) / "Library" / "Fonts");
#else
posix_directories = {
    "/usr/share/fonts",
    "/usr/local/share/fonts",
};
if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data)
    posix_directories.push_back(std::filesystem::path(data) / "fonts");
else if (const char* home = std::getenv("HOME"))
    posix_directories.push_back(std::filesystem::path(home) / ".local" / "share" / "fonts");
if (const char* home = std::getenv("HOME"))
    posix_directories.push_back(std::filesystem::path(home) / ".fonts");
#endif
for (const auto& directory : posix_directories) {
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) continue;
    auto it = std::filesystem::recursive_directory_iterator(
        directory, std::filesystem::directory_options::skip_permission_denied, ec);
    if (ec) { result.warning = "Some font directories could not be read."; continue; }
    const std::filesystem::recursive_directory_iterator end;
    for (; it != end; it.increment(ec)) {
        if (ec) { result.warning = "Some font directories could not be read."; ec.clear(); break; }
        if (it.depth() > 4) { it.disable_recursion_pending(); continue; }
        posix_add(it->path());
    }
}
std::sort(result.fonts.begin(), result.fonts.end(), [](const auto& a, const auto& b) {
    return a.name < b.name;
});
std::vector<bool> posix_duplicates(result.fonts.size());
for (size_t i = 0; i < result.fonts.size(); ++i)
    for (size_t j = i + 1; j < result.fonts.size(); ++j)
        if (result.fonts[i].name == result.fonts[j].name) posix_duplicates[i] = posix_duplicates[j] = true;
for (size_t i = 0; i < result.fonts.size(); ++i)
    if (posix_duplicates[i]) result.fonts[i].name += " (" + path_text(result.fonts[i].path.parent_path()) + ")";
#endif
    return result;
}
}
