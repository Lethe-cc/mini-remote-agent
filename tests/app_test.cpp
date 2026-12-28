#include "app.hpp"
#include <imgui_internal.h>
#include <GLFW/glfw3.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#if __has_include(<backends/imgui_impl_opengl3.h>)
#include <backends/imgui_impl_opengl3.h>
#else
#include <imgui_impl_opengl3.h>
#endif
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>

namespace {
#ifdef _WIN32
constexpr const char* config_directory_environment = "APPDATA";
constexpr const char* user_home_environment = "USERPROFILE";
int set_environment_variable(const char* name, const char* value) { return _putenv_s(name, value); }
int unset_environment_variable(const char* name) { return _putenv_s(name, ""); }
#else
constexpr const char* config_directory_environment = "XDG_CONFIG_HOME";
constexpr const char* user_home_environment = "HOME";
int set_environment_variable(const char* name, const char* value) { return setenv(name, value, 1); }
int unset_environment_variable(const char* name) { return unsetenv(name); }
#endif
// ClosePopupToLevel asserts on an empty stack, and startup no longer opens a
// dialog, so cleanup between test cases must check the stack first.
void close_open_popups() {
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty()) ImGui::ClosePopupToLevel(0, true);
}
// ImGui opens and closes popups one frame after they are requested, so a test
// that clicks "+ New connection" and then wants a clean stack must wait for the
// dialog to appear before dismissing it, and wait again until it is gone.
template<typename Frame>
void dismiss_connection_dialog(Frame frame) {
    auto& stack = ImGui::GetCurrentContext()->OpenPopupStack;
    for (int i = 0; i < 10 && stack.empty(); ++i) frame();
    close_open_popups();
    for (int i = 0; i < 10 && !stack.empty(); ++i) frame();
}
}

void test_local_directory() {
    struct Fixture {
        std::filesystem::path path = std::filesystem::temp_directory_path() / ("mrc-directory-" + std::to_string(std::random_device{}()));
        ~Fixture() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
    } fixture;
    std::filesystem::create_directories(fixture.path / "z-directory");
    std::filesystem::create_directory(fixture.path / "a-directory");
    { std::ofstream file(fixture.path / "z-file"); file << "123"; }
    { std::ofstream file(fixture.path / "a-file"); }
    mrc::LocalDirectory directory;
    auto wait = [&](uint64_t id) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (std::chrono::steady_clock::now() < deadline) {
            if (auto result = directory.poll()) {
                if (result->id != id) throw std::runtime_error("Stale directory result delivered");
                return std::move(*result);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw std::runtime_error("Local directory scan timed out");
    };
    const auto result = wait(directory.request(fixture.path));
    if (!result.error.empty() || result.path != std::filesystem::canonical(fixture.path) || result.entries.size() != 4)
        throw std::runtime_error("Local directory scan failed");
    const auto& entries = result.entries;
    if (entries[0].name != "a-directory" || !entries[0].directory || entries[0].regular ||
        entries[1].name != "z-directory" || entries[2].name != "a-file" || !entries[2].regular ||
        entries[3].name != "z-file" || entries[3].size != 3)
        throw std::runtime_error("Local directory ordering or file types incorrect");
    if (wait(directory.request(fixture.path / "missing")).error.empty())
        throw std::runtime_error("Invalid directory accepted");
    if (wait(directory.request(fixture.path / "a-file")).error.empty())
        throw std::runtime_error("Regular file accepted as directory");
    for (int index = 0; index < 20; ++index) directory.request(fixture.path / "missing");
    const auto latest = wait(directory.request(fixture.path / "a-directory"));
    if (!latest.error.empty() || !latest.entries.empty() || latest.path.filename() != "a-directory")
        throw std::runtime_error("Latest directory request was not used");
    directory.request(fixture.path);
}

void test_appearance_settings_round_trip() {
    struct Fixture {
        std::filesystem::path dir = std::filesystem::temp_directory_path() /
            ("mrc-appearance-" + std::to_string(std::random_device{}()));
        ~Fixture() { std::error_code ignored; std::filesystem::remove_all(dir, ignored); }
    } fixture;
    const mrc::AppearanceSettings expected{"C:/Fonts/Cascadia Code.ttf", 1.35f, 21.f};
    mrc::save_appearance_settings(fixture.dir, expected);
    auto loaded = mrc::load_appearance_settings(fixture.dir);
    if (loaded.terminal_font_path != expected.terminal_font_path ||
        std::abs(loaded.ui_scale - expected.ui_scale) > 0.001f ||
        std::abs(loaded.terminal_font_size - expected.terminal_font_size) > 0.001f)
        throw std::runtime_error("Appearance settings did not round-trip");
    {   // Files written before the font size existed must load with the default.
        std::ofstream legacy(fixture.dir / "appearance.txt");
        legacy << std::quoted(std::string("legacy.ttf")) << '\n' << 1.2f << '\n';
    }
    loaded = mrc::load_appearance_settings(fixture.dir);
    if (loaded.terminal_font_path != "legacy.ttf" || std::abs(loaded.ui_scale - 1.2f) > 0.001f ||
        std::abs(loaded.terminal_font_size - 17.f) > 0.001f)
        throw std::runtime_error("Legacy appearance file lost settings or defaulted size wrongly");
    {
        std::ofstream file(fixture.dir / "appearance.txt");
        file << std::quoted(std::string("font.ttf")) << '\n' << 9.f << '\n';
    }
    loaded = mrc::load_appearance_settings(fixture.dir);
    if (loaded.terminal_font_path != "font.ttf" || loaded.ui_scale != 2.f)
        throw std::runtime_error("Out-of-range appearance scale was not clamped");
    std::cout << "Appearance settings persist the selected font and UI scale\n";
}

#ifdef _WIN32
void test_windows_font_catalog() {
    struct Fixture {
        std::filesystem::path dir = std::filesystem::temp_directory_path() /
            ("mrc-fonts-" + std::to_string(std::random_device{}()));
        std::string previous{[] { const char* value = std::getenv("LOCALAPPDATA"); return value ? value : ""; }()};
        ~Fixture() {
            if (previous.empty()) unset_environment_variable("LOCALAPPDATA");
            else set_environment_variable("LOCALAPPDATA", previous.c_str());
            std::error_code ignored; std::filesystem::remove_all(dir, ignored);
        }
    } fixture;
    const auto system = mrc::terminal_font_options();
    const auto source = std::find_if(system.fonts.begin(), system.fonts.end(), [](const auto& font) {
        return font.path.extension() == L".ttf" || font.path.extension() == L".TTF";
    });
    if (source == system.fonts.end()) throw std::runtime_error("No supported Windows TrueType font found");
    const auto directory = fixture.dir / "Microsoft" / "Windows" / "Fonts";
    std::filesystem::create_directories(directory);
    const auto unicode_font = directory / L"terminal-\u6d4b\u8bd5.TTF";
    std::filesystem::copy_file(source->path, unicode_font);
    std::filesystem::copy_file(source->path, directory / L"unsupported.fon");
    { std::ofstream invalid(directory / L"invalid.ttf", std::ios::binary); invalid << "not a font"; }
    if (set_environment_variable("LOCALAPPDATA", fixture.dir.string().c_str()) != 0)
        throw std::runtime_error("Could not set test user font directory");
    const auto options = mrc::terminal_font_options();
    bool user_font = false;
    std::set<std::wstring> paths;
    for (const auto& option : options.fonts) {
        auto normalized = option.path.native();
        std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](wchar_t ch) {
            return static_cast<wchar_t>(std::towlower(ch));
        });
        if (!paths.insert(normalized).second) throw std::runtime_error("Duplicate Windows font path");
        if (option.path.filename() == unicode_font.filename()) user_font = true;
        if (option.path.filename() == L"unsupported.fon" || option.path.filename() == L"invalid.ttf")
            throw std::runtime_error("Unsupported or invalid font was offered");
    }
    if (!user_font || !mrc::supported_terminal_font(unicode_font))
        throw std::runtime_error("User font directory or Unicode filename was not supported");
    if (mrc::supported_terminal_font(directory / L"invalid.ttf"))
        throw std::runtime_error("Invalid font passed format validation");
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    const auto bytes = unicode_font.u8string();
    ImFont* loaded = mrc::load_terminal_font(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    ImGui::GetIO().Fonts->Build();
    const bool works = loaded && loaded->GetFontBaked(17.f) &&
                       loaded->GetFontBaked(17.f)->FindGlyphNoFallback('A');
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    if (!works) throw std::runtime_error("Catalogued Unicode-path font did not load");
    std::cout << "Windows font catalog found " << system.fonts.size() << " supported system fonts and user fonts\n";
}
#else
void test_posix_font_catalog() {
    struct Fixture {
        std::filesystem::path dir = std::filesystem::temp_directory_path() /
            ("mrc-posix-fonts-" + std::to_string(std::random_device{}()));
        std::string home, xdg_data;
        ~Fixture() {
            if (home.empty()) unset_environment_variable(user_home_environment);
            else set_environment_variable(user_home_environment, home.c_str());
            if (xdg_data.empty()) unset_environment_variable("XDG_DATA_HOME");
            else set_environment_variable("XDG_DATA_HOME", xdg_data.c_str());
            std::error_code ignored; std::filesystem::remove_all(dir, ignored);
        }
    } fixture;
    fixture.home = std::getenv(user_home_environment) ? std::getenv(user_home_environment) : "";
    if (const char* value = std::getenv("XDG_DATA_HOME")) fixture.xdg_data = value;
    const auto system = mrc::terminal_font_options();
    if (system.fonts.size() < 2)
        throw std::runtime_error("System font scan found fewer than two fonts");
    const auto source = std::find_if(system.fonts.begin(), system.fonts.end(), [](const auto& font) {
        return font.path.extension() == ".ttf";
    });
    if (source == system.fonts.end()) throw std::runtime_error("No supported TrueType font found");
    if (set_environment_variable(user_home_environment, fixture.dir.string().c_str()) != 0 ||
        set_environment_variable("XDG_DATA_HOME", (fixture.dir / "data").string().c_str()) != 0)
        throw std::runtime_error("Could not redirect the font directories");
    // One candidate layout per platform: $XDG_DATA_HOME/fonts and ~/.fonts on
    // Linux, ~/Library/Fonts on macOS. Populating all of them keeps the test
    // identical across platforms.
    const std::filesystem::path directories[] = {
        fixture.dir / "data" / "fonts",
        fixture.dir / ".fonts",
        fixture.dir / "Library" / "Fonts"};
    for (const auto& directory : directories) {
        std::filesystem::create_directories(directory / "nested");
        std::filesystem::copy_file(source->path, directory / "mrc-user-font.ttf");
        std::filesystem::copy_file(source->path, directory / "nested" / "mrc-nested-font.ttf");
        std::filesystem::copy_file(source->path, directory / "mrc-unsupported.fon");
        { std::ofstream invalid(directory / "mrc-invalid.ttf", std::ios::binary); invalid << "not a font"; }
    }
    const auto options = mrc::terminal_font_options();
    bool user_font = false, nested_font = false;
    std::set<std::string> paths;
    for (const auto& option : options.fonts) {
        if (!paths.insert(option.path.native()).second)
            throw std::runtime_error("Duplicate font path in the catalog");
        if (option.path.filename() == "mrc-user-font.ttf") user_font = true;
        if (option.path.filename() == "mrc-nested-font.ttf") nested_font = true;
        const auto name = option.path.filename().string();
        if (name == "mrc-unsupported.fon" || name == "mrc-invalid.ttf")
            throw std::runtime_error("Unsupported or invalid font was offered");
    }
    if (!user_font || !nested_font)
        throw std::runtime_error("User or nested font directory was not scanned");
    std::cout << "POSIX font catalog found " << system.fonts.size()
              << " system fonts and the user fixtures\n";
}
#endif

void test_app_applies_saved_ui_scale(ImFont* font) {
    const auto config_dir = mrc::config_directory();
    mrc::save_appearance_settings(config_dir, {"", 1.4f});
    {
        // The scale must apply from the App itself: startup no longer creates a
        // Session that could do it.
        mrc::App app(font);
        auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
        frame();
        if (std::abs(ImGui::GetStyle().FontScaleMain - 1.4f) > 0.001f)
            throw std::runtime_error("App did not apply the saved UI scale");
    }
    mrc::save_appearance_settings(config_dir, {"", 1.f});
    {
        mrc::App app(font);
        if (std::abs(ImGui::GetStyle().FontScaleMain - 1.f) > 0.001f)
            throw std::runtime_error("App did not restore the default UI scale");
    }
    std::cout << "App applies and restores the saved UI scale\n";
}

void test_connection_dialog_layout(ImFont* font) {
    auto& io = ImGui::GetIO();
    auto& style = ImGui::GetStyle();
    const auto config_dir = mrc::config_directory();
    mrc::save_appearance_settings(config_dir, {"", 2.f});
    {
        std::ofstream profile(config_dir / "connection.txt");
        profile << std::quoted(std::string("example.test")) << " 22 "
                << std::quoted(std::string("tester")) << " 1 "
                << std::quoted(std::string("key")) << '\n';
        std::ofstream history(config_dir / "saved_connections.txt");
        history << std::quoted(std::string("example.test")) << " 22 "
                << std::quoted(std::string("tester")) << " 1 "
                << std::quoted(std::string("key")) << '\n';
    }
    style.FontScaleDpi = 1.25f;
    auto run_case = [&](ImVec2 display, bool resize) {
        io.DisplaySize = display;
        mrc::App app(font);
        auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
        frame(); frame(); frame();
        ImGuiTabBar* connections = nullptr;
        auto& bars = ImGui::GetCurrentContext()->TabBars;
        for (int index = 0; index < bars.GetMapSize(); ++index) {
            auto* candidate = bars.TryGetMapData(index);
            if (!candidate || candidate->CurrFrameVisible != ImGui::GetFrameCount()) continue;
            for (auto& tab : candidate->Tabs)
                if (std::string_view(ImGui::TabBarGetTabName(candidate, &tab)) == "+ New connection")
                    connections = candidate;
        }
        if (!connections) throw std::runtime_error("Connection tab bar not found");
        ImVec2 target{};
        bool found = false;
        for (auto& tab : connections->Tabs) {
            if (std::string_view(ImGui::TabBarGetTabName(connections, &tab)) != "+ New connection") continue;
            target = ImVec2(connections->BarRect.Min.x + tab.Offset + tab.Width * .5f,
                            (connections->BarRect.Min.y + connections->BarRect.Max.y) * .5f);
            found = true;
            break;
        }
        if (!found) throw std::runtime_error("New connection button not found");
        io.AddMousePosEvent(target.x, target.y);
        frame(); io.AddMouseButtonEvent(0, true); frame(); io.AddMouseButtonEvent(0, false);
        frame(); frame(); frame(); frame(); frame();
        auto* window = ImGui::FindWindowByName("Connection settings");
        if (!window || !window->Active) throw std::runtime_error("Connection dialog is not open");
        if (window->Flags & (ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoResize))
            throw std::runtime_error("Connection dialog is not manually resizable");
        if (window->Size.x > display.x - 31.f || window->Size.y > display.y - 31.f)
            throw std::runtime_error("Connection dialog exceeds viewport");
        if (std::abs(window->Pos.x + window->Size.x * .5f - display.x * .5f) > 2.f ||
            std::abs(window->Pos.y + window->Size.y * .5f - display.y * .5f) > 2.f)
            throw std::runtime_error("Connection dialog is not initially centered: " +
                                     std::to_string(window->Pos.x) + "," + std::to_string(window->Pos.y) +
                                     " size " + std::to_string(window->Size.x) + "," + std::to_string(window->Size.y));
        if (window->ContentSize.x > window->InnerRect.GetWidth() + 1.f)
            throw std::runtime_error("Connection dialog content is horizontally clipped");
        if (resize) {
            const ImVec2 before_size = window->Size;
            const ImVec2 corner{window->Pos.x + window->Size.x - 3.f, window->Pos.y + window->Size.y - 3.f};
            io.AddMousePosEvent(corner.x, corner.y); frame();
            io.AddMouseButtonEvent(0, true); frame();
            io.AddMousePosEvent(corner.x + 100.f, corner.y + 60.f); frame(); frame();
            io.AddMouseButtonEvent(0, false); frame(); frame();
            if (window->Size.x < before_size.x + 50.f || window->Size.y < before_size.y + 30.f)
                throw std::runtime_error("Dragging the connection dialog border did not resize it");
            const ImVec2 resized = window->Size;
            frame();
            if (window->Size.x != resized.x || window->Size.y != resized.y)
                throw std::runtime_error("Connection dialog size was reset after resizing");
            const ImVec2 before_pos = window->Pos;
            const ImVec2 title{window->Pos.x + window->Size.x * .5f,
                               window->Pos.y + window->TitleBarHeight * .5f};
            io.AddMousePosEvent(title.x, title.y); frame();
            io.AddMouseButtonEvent(0, true); frame();
            io.AddMousePosEvent(title.x + 60.f, title.y + 30.f); frame(); frame();
            io.AddMouseButtonEvent(0, false); frame(); frame();
            if (window->Pos.x < before_pos.x + 30.f || window->Pos.y < before_pos.y + 15.f)
                throw std::runtime_error("Connection dialog position was reset after moving");
        }
        // The title bar must offer the standard close button and clicking it
        // must dismiss the modal (the old bottom Close button was removed).
        if (!window->HasCloseButton)
            throw std::runtime_error("Connection dialog title bar has no close button");
        auto& ctx = *ImGui::GetCurrentContext();
        const float button_size = ctx.FontSize;
        const ImVec2 cross{window->Pos.x + window->Size.x - ctx.Style.FramePadding.x - button_size * .5f,
                           window->Pos.y + window->TitleBarHeight * .5f};
        io.AddMousePosEvent(cross.x, cross.y); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame();
        // The cross clears *p_open while the title bar renders, and the popup
        // only closes on the following frame.
        frame(); frame();
        if (window->Active) throw std::runtime_error("Title bar close button did not dismiss the dialog");
        close_open_popups();
        frame();
    };
    run_case(ImVec2(1800, 1200), true);
    run_case(ImVec2(640, 480), false);
    style.FontScaleDpi = 1.f;
    mrc::save_appearance_settings(config_dir, {"", 1.f});
    { mrc::App app(font); }
    io.DisplaySize = ImVec2(1180, 780);
    std::cout << "Connection dialog scales, fits the viewport and supports resizing\n";
}

void test_terminal_context_menu(ImFont* font) {
    auto& io = ImGui::GetIO();
    auto& platform = ImGui::GetPlatformIO();
    const auto previous_get = platform.Platform_GetClipboardTextFn;
    const auto previous_set = platform.Platform_SetClipboardTextFn;
    void* previous_data = platform.Platform_ClipboardUserData;
    std::string clipboard;
    platform.Platform_ClipboardUserData = &clipboard;
    platform.Platform_GetClipboardTextFn = [](ImGuiContext* context) -> const char* {
        return static_cast<std::string*>(context->PlatformIO.Platform_ClipboardUserData)->c_str();
    };
    platform.Platform_SetClipboardTextFn = [](ImGuiContext* context, const char* text) {
        *static_cast<std::string*>(context->PlatformIO.Platform_ClipboardUserData) = text;
    };
    {
        mrc::App app(font);
        auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
        auto click = [&](ImVec2 position, int button) {
            io.AddMousePosEvent(position.x, position.y); frame();
            io.AddMouseButtonEvent(button, true); frame();
            io.AddMouseButtonEvent(button, false); frame();
        };
        frame();
        close_open_popups();
        frame(); frame();
        auto& context = *ImGui::GetCurrentContext();
        // Startup is the empty page; open one SSH tab without the dialog (a
        // dialog dismissed without connecting discards its tab) so the
        // terminal screen exists.
        app.open_new_connection(false);
        frame(); frame();
        click(ImVec2(10, 10), ImGuiMouseButton_Right);
        if (!context.OpenPopupStack.empty()) {
            const char* name = context.OpenPopupStack[0].Window ? context.OpenPopupStack[0].Window->Name : "?";
            throw std::runtime_error(std::string("Terminal menu opened outside the terminal: ") + name);
        }
        ImGuiWindow* screen = nullptr;
        for (auto* window : context.Windows)
            if (window->Active && std::string_view(window->Name).find("Terminal screen") != std::string_view::npos)
                screen = window;
        if (!screen) throw std::runtime_error("Terminal screen not found");
        const ImVec2 origin = screen->DC.CursorStartPos;
        auto open_menu = [&] {
            click(ImVec2(origin.x + 30.f, origin.y + 10.f), ImGuiMouseButton_Right);
            frame();
            if (context.OpenPopupStack.Size != 1 || !context.OpenPopupStack[0].Window)
                throw std::runtime_error("Right-click did not open the terminal menu");
            return context.OpenPopupStack[0].Window;
        };
        auto menu_item = [&](ImGuiWindow* popup, int row) {
            return ImVec2(popup->Pos.x + popup->Size.x * .5f,
                          popup->Pos.y + ImGui::GetStyle().WindowPadding.y +
                          ImGui::GetTextLineHeightWithSpacing() * (row + .5f));
        };
        auto* popup = open_menu();
        clipboard = "unchanged";
        click(menu_item(popup, 1), ImGuiMouseButton_Left);
        if (context.OpenPopupStack.empty() || clipboard != "unchanged")
            throw std::runtime_error("Disconnected terminal accepted paste");
        click(menu_item(popup, 0), ImGuiMouseButton_Left);
        if (!context.OpenPopupStack.empty() || clipboard != app.terminal_text())
            throw std::runtime_error("Copy without a selection did not copy the visible screen");
        const ImVec2 start{origin.x + 5.f, origin.y + 10.f};
        io.AddMousePosEvent(start.x, start.y); frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, true); frame();
        io.AddMousePosEvent(start.x + 45.f, start.y); frame(); frame();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, false); frame();
        popup = open_menu();
        click(menu_item(popup, 0), ImGuiMouseButton_Left);
        if (clipboard.empty() || clipboard.size() >= 20 || clipboard.find_first_not_of(' ') != std::string::npos)
            throw std::runtime_error("Right-click did not preserve and copy the terminal selection");
    }
    platform.Platform_GetClipboardTextFn = previous_get;
    platform.Platform_SetClipboardTextFn = previous_set;
    platform.Platform_ClipboardUserData = previous_data;
    std::cout << "Terminal context menu copies and disables paste while disconnected\n";
}

void test_start_page_recent_connections(ImFont* font) {
    const auto config_dir = mrc::config_directory();
    std::filesystem::create_directories(config_dir);
    {
        std::ofstream history(config_dir / "saved_connections.txt");
        history << std::quoted(std::string("recent.test")) << " 2222 "
                << std::quoted(std::string("alice")) << " 1 "
                << std::quoted(std::string("/keys/alice")) << '\n';
        history << std::quoted(std::string("older.test")) << " 22 "
                << std::quoted(std::string("bob")) << " 0 \"\"\n";
    }
    mrc::App app(font);
    auto& io = ImGui::GetIO();
    auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
    auto click = [&](ImVec2 position) {
        io.AddMousePosEvent(position.x, position.y); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
    };
    frame(); frame();
    // Click the first recent row. Layout inside the main window:
    // "No connection", Spacing, "Recent connections", then one Selectable per
    // entry; measure from the window's content start instead of guessing.
    auto* main_window = ImGui::FindWindowByName("Mini Remote Client");
    if (!main_window) throw std::runtime_error("Main window not found");
    const float line = ImGui::GetTextLineHeightWithSpacing();
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    auto& bars = ImGui::GetCurrentContext()->TabBars;
    ImGuiTabBar* bar = nullptr;
    for (int index = 0; index < bars.GetMapSize(); ++index) {
        auto* candidate = bars.TryGetMapData(index);
        if (candidate && candidate->CurrFrameVisible == ImGui::GetFrameCount()) bar = candidate;
    }
    if (!bar) throw std::runtime_error("Connections tab bar not found");
    // Below the bar: "No connection", Spacing, "Recent connections", rows.
    const float rows_top = bar->BarRect.Max.y + spacing + line + spacing + line;
    const ImVec2 first_row{main_window->WorkRect.Min.x + 40, rows_top + line * .5f};
    click(first_row);
    frame(); frame();
    if (app.session_count() != 1) throw std::runtime_error("Recent click did not create a tab");
    if (app.host() != "recent.test" || app.username() != "alice")
        throw std::runtime_error("Recent click did not prefill the saved identity: " +
                                 app.host() + "/" + app.username());
    if (ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("Recent click did not open the connection dialog");
    close_open_popups();
    frame(); frame();
    if (app.session_count() != 0)
        throw std::runtime_error("Dialog dismissed without connecting should discard the tab");
    std::cout << "Start page recent connections prefill the connection dialog\n";
}

void test_multiple_connection_tabs(ImFont* font, bool live_wsl = false) {
    const auto config_dir = mrc::config_directory();
    std::filesystem::create_directories(config_dir);
    auto profile = [&](const char* host, const char* user) {
        std::ofstream file(config_dir / "connection.txt");
        file << std::quoted(std::string(host)) << " 22 "
             << std::quoted(std::string(user)) << " 0 \"\"\n";
    };
    profile("first.example", "first");
    mrc::App app(font);
    auto& io = ImGui::GetIO();
    auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
    auto click = [&](ImVec2 position) {
        io.AddMousePosEvent(position.x, position.y); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
    };
    auto connections = [&]() -> ImGuiTabBar* {
        auto& bars = ImGui::GetCurrentContext()->TabBars;
        for (int index = 0; index < bars.GetMapSize(); ++index) {
            auto* bar = bars.TryGetMapData(index);
            if (!bar || bar->CurrFrameVisible != ImGui::GetFrameCount()) continue;
            for (auto& tab : bar->Tabs)
                if (std::string_view(ImGui::TabBarGetTabName(bar, &tab)) == "+ New connection") return bar;
        }
        throw std::runtime_error("Connection tab bar not found");
    };
    auto tab_position = [&](const char* name, bool close = false) {
        auto* bar = connections();
        for (auto& tab : bar->Tabs) {
            if (std::string_view(ImGui::TabBarGetTabName(bar, &tab)).find(name) == 0) {
                const float x = close ? tab.Width - ImGui::GetStyle().FramePadding.x - ImGui::GetFontSize() * .5f : tab.Width * .5f;
                return ImVec2(bar->BarRect.Min.x + tab.Offset + x,
                              (bar->BarRect.Min.y + bar->BarRect.Max.y) * .5f);
            }
        }
        std::string names;
        for (auto& t : bar->Tabs) names += std::string(ImGui::TabBarGetTabName(bar, &t)) + " | ";
        throw std::runtime_error(std::string("Connection tab not found: looking for [") + name + "] have " + names);
    };
    frame(); frame();
    // Startup shows the empty start page: no tab and no dialog.
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("Connection dialog opened on startup");
    auto session_tab_items = [&] {
        size_t count = 0;
        for (auto& tab : connections()->Tabs)
            if (std::string_view(ImGui::TabBarGetTabName(connections(), &tab))
                    .find("###connection-") != std::string_view::npos) ++count;
        return count;
    };
    if (!app.host().empty() || session_tab_items() != 0)
        throw std::runtime_error("Startup created a connection tab");
    // Profile A: the clicked tab loads it; two later tabs snapshot it as their
    // identity (discards and additions settle at frame end, so profile writes
    // must happen outside the frame that creates a session).
    profile("first.example", "first");
    click(tab_position("+ New connection"));
    frame(); frame();
    if (app.host() != "first.example")
        throw std::runtime_error("First manual tab did not load the saved profile");
    if (ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("New connection did not open its connection dialog");
    // Dismissing the dialog without ever connecting must drop the tab again.
    close_open_popups();
    frame(); frame();
    if (app.session_count() != 0 || !app.host().empty())
        throw std::runtime_error("Never-connected tab survived closing its dialog");
    if (session_tab_items() != 0)
        throw std::runtime_error("Discarded tab left a stale tab item");
    profile("second.example", "second");
    frame();
    app.open_new_connection(false);
    frame();
    profile("first.example", "first");
    frame();
    app.open_new_connection(false);
    frame(); frame();
    if (app.host() != "first.example") throw std::runtime_error("New connection tab was not selected");
    click(tab_position("second.example"));
    if (app.host() != "second.example" || app.username() != "second")
        throw std::runtime_error("Switching tabs lost the second connection identity");
    click(tab_position("first.example"));
    if (app.host() != "first.example" || app.username() != "first")
        throw std::runtime_error("Switching tabs lost the first connection identity");
    // Disconnect forgets the identity, renaming the tab to the placeholder;
    // the untouched tab must keep its connection state.
    app.disconnect();
    frame();
    click(tab_position("second.example"));
    if (app.host() != "second.example" || app.username() != "second")
        throw std::runtime_error("Disconnecting one tab affected another");
    click(tab_position("New connection###", true));
    if (session_tab_items() != 1 || app.host() != "second.example" || app.username() != "second")
        throw std::runtime_error("Closing one tab affected another connection");
#ifdef _WIN32
    click(tab_position("+ Local"));
    auto& context = *ImGui::GetCurrentContext();
    if (context.OpenPopupStack.Size != 1 || !context.OpenPopupStack[0].Window)
        throw std::runtime_error("Local terminal menu did not open");
    const auto* popup = context.OpenPopupStack[0].Window;
    io.AddMousePosEvent(popup->Pos.x + popup->Size.x * .5f,
                        popup->Pos.y + ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * 1.5f);
    for (int i = 0; i < 50 && context.OpenPopupStack.Size < 2; ++i) frame();
    if (context.OpenPopupStack.Size < 2 || !context.OpenPopupStack[1].Window)
        throw std::runtime_error("Second local menu item must open the WSL distribution list");
    click(ImVec2(popup->Pos.x + popup->Size.x * .5f,
                 popup->Pos.y + ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * .5f));
    frame(); frame();
    if (app.host() != "PowerShell" || !app.connected())
        throw std::runtime_error("PowerShell tab did not start");
    if (live_wsl) {
        ImGuiWindow* screen = nullptr;
        for (auto* window : context.Windows)
            if (window->Active && std::string_view(window->Name).find("Terminal screen") != std::string_view::npos)
                screen = window;
        if (!screen) throw std::runtime_error("PowerShell terminal screen not found");
        click(ImVec2(screen->DC.CursorStartPos.x + 10.f, screen->DC.CursorStartPos.y + 10.f));
        io.AddInputCharactersUTF8("Write-Output ('GUI' + '-PS-OK')");
        frame();
        io.AddKeyEvent(ImGuiKey_Enter, true); frame();
        io.AddKeyEvent(ImGuiKey_Enter, false); frame();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (std::chrono::steady_clock::now() < deadline && app.terminal_text().find("GUI-PS-OK") == std::string::npos) {
            frame();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (app.terminal_text().find("GUI-PS-OK") == std::string::npos)
            throw std::runtime_error("PowerShell UI did not receive shell output: " + app.terminal_text());
        std::cout << "PowerShell UI shell command received output\n" << std::flush;
    }
    auto& bars = context.TabBars;
    for (int index = 0; index < bars.GetMapSize(); ++index) {
        auto* bar = bars.TryGetMapData(index);
        if (!bar || bar->CurrFrameVisible != ImGui::GetFrameCount()) continue;
        for (auto& tab : bar->Tabs)
            if (std::string_view(ImGui::TabBarGetTabName(bar, &tab)) == "Files")
                throw std::runtime_error("Local terminal exposed the SFTP view");
    }
    click(tab_position("PowerShell", true));
    frame();
    if (app.host() != "second.example")
        throw std::runtime_error("Closing local terminal affected SSH tab");
    if (live_wsl) {
        const auto catalog = mrc::installed_wsl_distributions();
        if (catalog.names.empty()) throw std::runtime_error("No installed WSL distributions for the live test");
        const auto ubuntu = std::find(catalog.names.begin(), catalog.names.end(), "Ubuntu");
        const auto chosen = ubuntu != catalog.names.end() ? ubuntu : catalog.names.begin();
        {
            click(tab_position("+ Local"));
            if (context.OpenPopupStack.Size != 1 || !context.OpenPopupStack[0].Window)
                throw std::runtime_error("Local menu did not reopen");
            popup = context.OpenPopupStack[0].Window;
            const ImVec2 menu_pos{popup->Pos.x + popup->Size.x * .5f,
                popup->Pos.y + ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * 1.5f};
            io.AddMousePosEvent(menu_pos.x, menu_pos.y);
            for (int i = 0; i < 50 && context.OpenPopupStack.Size < 2; ++i) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (context.OpenPopupStack.Size < 2 || !context.OpenPopupStack[1].Window)
                throw std::runtime_error("WSL distribution submenu did not open");
            const auto* submenu = context.OpenPopupStack[1].Window;
            const auto position = std::distance(catalog.names.begin(), chosen);
            click(ImVec2(submenu->Pos.x + submenu->Size.x * .5f,
                         submenu->Pos.y + ImGui::GetStyle().WindowPadding.y +
                         ImGui::GetTextLineHeightWithSpacing() * (static_cast<float>(position) + .5f)));
            frame(); frame();
            const std::string label = "WSL: " + *chosen;
            if (app.host() != label) throw std::runtime_error("Chosen WSL distribution did not open");
            ImGuiWindow* screen = nullptr;
            for (auto* window : context.Windows)
                if (window->Active && std::string_view(window->Name).find("Terminal screen") != std::string_view::npos)
                    screen = window;
            if (!screen) throw std::runtime_error("Chosen WSL terminal screen not found");
            click(ImVec2(screen->DC.CursorStartPos.x + 10.f, screen->DC.CursorStartPos.y + 10.f));
            io.AddInputCharactersUTF8("printf 'UI-DISTRO=%s\\n' \"$WSL_DISTRO_NAME\"");
            frame();
            io.AddKeyEvent(ImGuiKey_Enter, true); frame();
            io.AddKeyEvent(ImGuiKey_Enter, false); frame();
            const auto distro_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
            while (std::chrono::steady_clock::now() < distro_deadline &&
                   app.terminal_text().find("UI-DISTRO=" + *chosen) == std::string::npos) {
                frame();
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (app.terminal_text().find("UI-DISTRO=" + *chosen) == std::string::npos)
                throw std::runtime_error("Selected WSL did not report its distribution: " + app.terminal_text());
            click(tab_position(label.c_str(), true));
            std::cout << "WSL distribution menu launched " << *chosen << '\n' << std::flush;
        }
    }
#else
    (void)live_wsl;
#endif
    click(tab_position("second.example", true));
    frame(); frame();
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty() || app.session_count() != 0 || !app.host().empty())
        throw std::runtime_error("Closing the last tab unexpectedly opened a connection dialog");
#ifdef _WIN32
    click(tab_position("+ Local"));
    if (context.OpenPopupStack.Size != 1 || !context.OpenPopupStack[0].Window)
        throw std::runtime_error("Local menu unavailable in empty state");
    popup = context.OpenPopupStack[0].Window;
    click(ImVec2(popup->Pos.x + popup->Size.x * .5f,
                 popup->Pos.y + ImGui::GetStyle().WindowPadding.y + ImGui::GetTextLineHeightWithSpacing() * .5f));
    frame(); frame();
    if (app.host() != "PowerShell" || !app.connected() || !context.OpenPopupStack.empty())
        throw std::runtime_error("Local session could not be opened from empty state");
    click(tab_position("PowerShell", true));
    frame(); frame();
#endif
    click(tab_position("+ New connection"));
    frame(); frame();
    if (ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("Cannot create an SSH session from empty state");
    // Connect once (the fake host fails in the background) so the disconnect
    // below keeps the tab; a never-connected tab would be discarded instead.
    app.connect();
    frame();
    app.disconnect();
    frame(); frame();
    if (app.session_count() != 1)
        throw std::runtime_error("Connected-then-disconnected tab was discarded");
    if (!ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("Disconnect left the connection dialog open");
    const auto* bar = connections();
    const auto* main_window = ImGui::FindWindowByName("Mini Remote Client");
    if (!main_window) throw std::runtime_error("Main window not found");
    const auto& style = ImGui::GetStyle();
    const float x = main_window->WorkRect.Min.x + ImGui::CalcTextSize("Mini Remote Client").x +
                    style.ItemSpacing.x + ImGui::CalcTextSize("/ No connection").x + style.ItemSpacing.x +
                    (ImGui::CalcTextSize("Connection").x + style.FramePadding.x * 2.f) * .5f;
    const float y = bar->BarRect.Max.y + style.ItemSpacing.y + ImGui::GetFrameHeight() * .5f;
    click(ImVec2(x, y));
    if (ImGui::GetCurrentContext()->OpenPopupStack.empty())
        throw std::runtime_error("Connection button did not reopen the dialog after disconnect");
    ImGui::ClosePopupToLevel(0, true);
    frame();
    std::cout << "Connection tabs preserve independent identities and disconnect independently\n";
}

void test_live_connection_tabs(ImFont* font, int first_port, int second_port,
                               const std::string& key, const std::filesystem::path& known_hosts) {
    const auto config_dir = mrc::config_directory();
    std::filesystem::create_directories(config_dir);
    std::filesystem::copy_file(known_hosts, config_dir / "known_hosts",
                               std::filesystem::copy_options::overwrite_existing);
    auto profile = [&](int port) {
        std::ofstream file(config_dir / "connection.txt");
        file << std::quoted(std::string("127.0.0.1")) << ' ' << port << ' '
             << std::quoted(std::string("test")) << " 1 " << std::quoted(key) << '\n';
    };
    auto& io = ImGui::GetIO();
    profile(first_port);
    mrc::App app(font);
    auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
    auto click = [&](ImVec2 position) {
        io.AddMousePosEvent(position.x, position.y); frame();
        io.AddMouseButtonEvent(0, true); frame();
        io.AddMouseButtonEvent(0, false); frame(); frame();
    };
    auto tab_position = [&](const char* name, bool close = false) {
        auto& bars = ImGui::GetCurrentContext()->TabBars;
        for (int index = 0; index < bars.GetMapSize(); ++index) {
            auto* bar = bars.TryGetMapData(index);
            if (!bar || bar->CurrFrameVisible != ImGui::GetFrameCount()) continue;
            for (auto& tab : bar->Tabs) {
                if (std::string_view(ImGui::TabBarGetTabName(bar, &tab)).find(name) != std::string_view::npos) {
                    const float x = close ? tab.Width - ImGui::GetStyle().FramePadding.x - ImGui::GetFontSize() * .5f : tab.Width * .5f;
                    return ImVec2(bar->BarRect.Min.x + tab.Offset + x, (bar->BarRect.Min.y + bar->BarRect.Max.y) * .5f);
                }
            }
        }
        throw std::runtime_error("Live connection tab not found");
    };
    auto wait_until = [&](auto predicate, const char* message) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (std::chrono::steady_clock::now() < deadline) {
            frame();
            if (predicate()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        throw std::runtime_error(message);
    };
    auto send_marker = [&](const char* marker) {
        ImGuiWindow* screen = nullptr;
        for (auto* window : ImGui::GetCurrentContext()->Windows)
            if (window->Active && std::string_view(window->Name).find("Terminal screen") != std::string_view::npos)
                screen = window;
        if (!screen) throw std::runtime_error("Live terminal screen not found");
        click(ImVec2(screen->DC.CursorStartPos.x + 10.f, screen->DC.CursorStartPos.y + 10.f));
        for (int index = 0; index < 30; ++index) { frame(); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        io.AddInputCharactersUTF8(marker);
        frame();
        wait_until([&] { return app.terminal_text().find(marker) != std::string::npos; },
                   "Live terminal did not echo input");
    };
    frame(); frame();
    // Startup is the empty page: open the first tab and connect from its
    // creation dialog — connecting first matters because dismissing that
    // dialog without ever connecting discards the tab.
    click(tab_position("+ New connection"));
    frame(); frame();
    if (!app.connect()) throw std::runtime_error("First tab rejected connection");
    dismiss_connection_dialog(frame);
    wait_until([&] { return app.connected(); }, "First tab did not connect");
    send_marker("FIRST_TAB");
    profile(second_port);
    click(tab_position("+ New connection"));
    frame(); frame();
    // Connect before dismissing: closing a never-connected dialog discards its tab.
    if (!app.connect()) throw std::runtime_error("Second tab rejected connection");
    close_open_popups();
    frame();
    wait_until([&] { return app.connected(); }, "Second tab did not connect");
    send_marker("SECOND_TAB");
    if (app.terminal_text().find("FIRST_TAB") != std::string::npos)
        throw std::runtime_error("First terminal output appeared in the second tab");
    click(tab_position("###connection-1"));
    if (!app.connected() || app.terminal_text().find("FIRST_TAB") == std::string::npos ||
        app.terminal_text().find("SECOND_TAB") != std::string::npos)
        throw std::runtime_error("Switching tabs lost or mixed first terminal state");
    click(tab_position("###connection-2"));
    click(tab_position("###connection-1", true));
    if (!app.connected() || app.terminal_text().find("SECOND_TAB") == std::string::npos)
        throw std::runtime_error("Closing the first tab interrupted the second");
    send_marker("STILL_CONNECTED");
    std::cout << "Live connection tabs retain independent terminals after switching and closing\n";
}

void test_identity_cleared_on_disconnect(ImFont* font) {
    struct Fixture {
        std::filesystem::path dir = std::filesystem::temp_directory_path() / ("mrc-profile-" + std::to_string(std::random_device{}()));
        std::string previous{[] { const char* value = std::getenv(config_directory_environment); return value ? std::string(value) : std::string(); }()};
        std::string previous_home{[] { const char* value = std::getenv(user_home_environment); return value ? std::string(value) : std::string(); }()};
        Fixture() {
            std::filesystem::create_directories(dir / "mini-remote-client");
            std::filesystem::create_directories(dir / ".ssh");
            { std::ofstream key(dir / ".ssh" / "id_ed25519"); key << "test"; }
            std::ofstream file(dir / "mini-remote-client" / "connection.txt");
            file << std::quoted(std::string("127.0.0.1")) << '\n' << 1 << '\n'
                 << std::quoted(std::string("tester")) << '\n' << 0 << '\n'
                 << std::quoted(std::string()) << '\n';
            if (set_environment_variable(config_directory_environment, dir.string().c_str()) != 0)
                throw std::runtime_error("Could not set temporary configuration directory");
            if (set_environment_variable(user_home_environment, dir.string().c_str()) != 0)
                throw std::runtime_error("Could not set temporary user home directory");
        }
        ~Fixture() {
            if (previous.empty()) unset_environment_variable(config_directory_environment);
            else set_environment_variable(config_directory_environment, previous.c_str());
            if (previous_home.empty()) unset_environment_variable(user_home_environment);
            else set_environment_variable(user_home_environment, previous_home.c_str());
            std::error_code ignored; std::filesystem::remove_all(dir, ignored);
        }
    } fixture;
    mrc::App app(font);
    auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
    frame();
    // Startup is the tabless start page; open a session programmatically — the
    // empty-state click path is covered by test_multiple_connection_tabs.
    app.open_new_connection();
    frame();
    if (app.host() != "127.0.0.1" || app.username() != "tester")
        throw std::runtime_error("Saved profile did not restore the connection fields");
    if (!app.connect()) throw std::runtime_error("Connection request was rejected");
    // The dialog must not be dismissed before connecting: a never-connected
    // dialog discards its tab.
    dismiss_connection_dialog(frame);
    // Nothing listens on port 1, so both workers fail and close the session.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline && (!app.host().empty() || !app.username().empty())) {
        frame();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!app.host().empty() || !app.username().empty())
        throw std::runtime_error("Disconnect kept the previous host or username");
    if (app.connected()) throw std::runtime_error("Failed connection reported as connected");
    {
        const auto expected_path = (fixture.dir / ".ssh" / "id_ed25519").u8string();
        const std::string expected_key(reinterpret_cast<const char*>(expected_path.data()), expected_path.size());
        std::ifstream profile(fixture.dir / "mini-remote-client" / "connection.txt");
        std::string host, username, key;
        int port = 0, mode = 0;
        if (!(profile >> std::quoted(host) >> port >> std::quoted(username) >> mode >> std::quoted(key)))
            throw std::runtime_error("Saved connection profile could not be read");
        if (key != expected_key) throw std::runtime_error("Default private key path was not selected");
        std::ifstream history(fixture.dir / "mini-remote-client" / "saved_connections.txt");
        if (!(history >> std::quoted(host) >> port >> std::quoted(username) >> mode >> std::quoted(key)))
            throw std::runtime_error("Saved server list could not be read");
        if (host != "127.0.0.1" || port != 1 || username != "tester" || mode != 0 ||
            key != expected_key)
            throw std::runtime_error("Saved server profile did not preserve connection settings");
    }
    app.disconnect();
    frame();
    // The screen of the session that just ended is gone, not merely scrolled away.
    // An empty terminal renders as one blank line per row, so check for printable
    // content rather than an empty string.
    const auto text = app.terminal_text();
    if (text.find_first_not_of(" \n\t") != std::string::npos)
        throw std::runtime_error("Disconnect left remote terminal output on screen");
    frame();
    frame();
    // The settings dialog dismisses itself once the session is closed, so the user
    // never has to clear the fields or close the window by hand.
    if (auto& context = *ImGui::GetCurrentContext(); context.OpenPopupStack.Size != 0)
        throw std::runtime_error("Connection dialog stayed open after disconnect");
    frame();
    if (ImGui::GetDrawData()->TotalVtxCount == 0) throw std::runtime_error("Disconnected view is blank");
    // The cleared identity must not come back on a later start either. The
    // start page is tabless, so the check only means something once a new
    // session reads the saved profile.
    {
        mrc::App restarted(font);
        auto restarted_frame = [&] { ImGui::NewFrame(); restarted.draw(); ImGui::Render(); };
        restarted_frame();
        // Skip the dialog entirely: a dismissed never-connected dialog would
        // discard the tab, and this check is about the loaded profile fields.
        restarted.open_new_connection(false);
        restarted_frame(); restarted_frame();
        if (!restarted.host().empty() || !restarted.username().empty())
            throw std::runtime_error("Reloading the profile restored the previous host or username");
    }
    std::cout << "Disconnect clears the entered host and username\n";
}

void test_terminal_font_covers_cjk() {
    // Runs against its own context so the shared font atlas of the UI tests stays put.
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImFont* font = mrc::load_terminal_font();
    io.Fonts->Build();
    bool han = false, boxes = false;
    if (font) {
        if (ImFontBaked* baked = font->GetFontBaked(17.f)) {
            auto covers = [&](unsigned cp) { return baked->FindGlyphNoFallback((ImWchar)cp) != nullptr; };
            han = covers(0x4e2d) && covers(0x56fd);            // 中国
            boxes = covers(0x251c) && covers(0x2500) && covers(0x03bb); // ├ ─ λ
        }
    }
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    if (!font) throw std::runtime_error("Terminal font failed to load");
    if (!han) throw std::runtime_error("Terminal font has no Han glyphs; Chinese output renders as fallback boxes");
    if (!boxes) throw std::runtime_error("Terminal font cannot draw box-drawing or Greek cells");
    std::cout << "Terminal font covers Han and box-drawing glyphs\n";
}

void test_terminal_font_ranges_cover_prompt_icons() {
    // starship and powerlevel10k draw their icons from the private use area, so the
    // ranges must include it or the whole prompt turns into question marks.
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    bool pua = false, technical = false, dingbats = false;
    for (const ImWchar* range = mrc::terminal_glyph_ranges(io.Fonts); range && range[0]; range += 2) {
        if (range[0] <= 0xE0A0 && 0xE0A0 <= range[1]) pua = true;          // powerline branch icon
        if (range[0] <= 0x23F1 && 0x23F1 <= range[1]) technical = true;    // ⏱
        if (range[0] <= 0x2714 && 0x2714 <= range[1]) dingbats = true;     // ✔
    }
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    if (!pua) throw std::runtime_error("Private use area missing from the terminal glyph ranges");
    if (!technical) throw std::runtime_error("Misc technical block missing from the terminal glyph ranges");
    if (!dingbats) throw std::runtime_error("Dingbats block missing from the terminal glyph ranges");
    std::cout << "Terminal glyph ranges cover private-use-area and symbol blocks\n";
}

void test_icon_font_merge() {
    // Only meaningful where a Nerd Font or Powerline font is actually installed.
    std::filesystem::path icon;
    if (const char* home = std::getenv("HOME")) {
        const auto directory = std::filesystem::path(home) / "Library" / "Fonts";
        std::error_code ignored;
        for (const auto& entry : std::filesystem::directory_iterator(directory, ignored)) {
            const auto name = entry.path().filename().string();
            if (name.find("Nerd") == std::string::npos && name.find("Powerline") == std::string::npos) continue;
            icon = entry.path();
            break;
        }
    }
    if (icon.empty()) {
        std::cout << "No icon font installed; skipping private-use-area coverage\n";
        return;
    }
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ImGuiContext* context = ImGui::CreateContext();
    ImGui::SetCurrentContext(context);
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    if (set_environment_variable("MRC_ICON_FONT", icon.string().c_str()) != 0)
        throw std::runtime_error("Could not set icon font environment variable");
    ImFont* font = mrc::load_terminal_font();
    io.Fonts->Build();
    bool branch = false, latin = false;
    if (font) {
        if (ImFontBaked* baked = font->GetFontBaked(17.f)) {
            branch = baked->FindGlyphNoFallback((ImWchar)0xE0A0) != nullptr;
            latin = baked->FindGlyphNoFallback((ImWchar)'M') != nullptr;
        }
    }
    unset_environment_variable("MRC_ICON_FONT");
    ImGui::DestroyContext(context);
    ImGui::SetCurrentContext(previous);
    if (!branch)
        throw std::runtime_error("Merged icon font did not provide the powerline branch glyph");
    if (!latin)
        throw std::runtime_error("Merging the icon font lost the primary monospace face");
    std::cout << "Icon font merge covers private-use-area glyphs (" << icon.filename().string() << ")\n";
}

int main(int argc, char** argv) {
    struct ConfigFixture {
        std::filesystem::path dir = std::filesystem::temp_directory_path() /
            ("mrc-app-config-" + std::to_string(std::random_device{}()));
        std::string previous{[] {
            const char* value = std::getenv(config_directory_environment);
            return value ? std::string(value) : std::string();
        }()};
        ConfigFixture() {
            std::filesystem::create_directories(dir);
            if (set_environment_variable(config_directory_environment, dir.string().c_str()) != 0)
                throw std::runtime_error("Could not set temporary configuration directory");
        }
        ~ConfigFixture() {
            if (previous.empty()) unset_environment_variable(config_directory_environment);
            else set_environment_variable(config_directory_environment, previous.c_str());
            std::error_code ignored;
            std::filesystem::remove_all(dir, ignored);
        }
    } config_fixture;
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1180, 780);
    io.DeltaTime = 1.0f / 60;
    auto* font = io.Fonts->AddFontDefault();
    io.Fonts->Build();
    if (argc == 2 && std::string_view(argv[1]) == "--live-wsl") {
        int live_result = 0;
        try { test_multiple_connection_tabs(font, true); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; live_result = 1; }
        ImGui::DestroyContext();
        return live_result;
    }
    if (argc == 6 && std::string_view(argv[1]) == "--live-tabs") {
        int live_result = 0;
        try {
            test_live_connection_tabs(font, std::stoi(argv[2]), std::stoi(argv[3]), argv[4], argv[5]);
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            live_result = 1;
        }
        ImGui::DestroyContext();
        return live_result;
    }
    int result = 0;
    try {
        test_local_directory();
        test_appearance_settings_round_trip();
#ifdef _WIN32
        test_windows_font_catalog();
#else
        test_posix_font_catalog();
#endif
        test_terminal_font_covers_cjk();
        test_terminal_font_ranges_cover_prompt_icons();
        test_icon_font_merge();
        test_app_applies_saved_ui_scale(font);
        test_start_page_recent_connections(font);
        test_connection_dialog_layout(font);
        test_terminal_context_menu(font);
        test_multiple_connection_tabs(font);
        mrc::App app(font);
        auto frame = [&] { ImGui::NewFrame(); app.draw(); ImGui::Render(); };
        frame();
        close_open_popups();
        frame();
        auto& context = *ImGui::GetCurrentContext();
        // The view tabs live inside a session, and startup is the empty page,
        // so click "+ New connection" first and dismiss its dialog.
        // The view tabs live inside a session, and startup is the empty page,
        // so open one first — without the connection dialog, which the other
        // tests already cover through real clicks.
        app.open_new_connection(false);
        frame(); frame();
        auto find_views = [&]() -> ImGuiTabBar* {
            for (int index = 0; index < context.TabBars.GetMapSize(); ++index) {
                auto* candidate = context.TabBars.TryGetMapData(index);
                if (candidate && candidate->CurrFrameVisible == ImGui::GetFrameCount() && candidate->Tabs.Size == 2 &&
                    std::string_view(ImGui::TabBarGetTabName(candidate, &candidate->Tabs[0])) == "Terminal" &&
                    std::string_view(ImGui::TabBarGetTabName(candidate, &candidate->Tabs[1])) == "Files")
                    return candidate;
            }
            return nullptr;
        };
        auto* views = find_views();
        if (!views) throw std::runtime_error("Expected terminal and file tabs");
        // Re-measure after one settled frame (see open_tab note).
        frame();
        views = find_views();
        if (!views) throw std::runtime_error("View tab bar vanished before measuring");
        auto& bar = *views;
        const auto expected = bar.Tabs[1].ID;
        const ImVec2 target{bar.BarRect.Min.x + bar.Tabs[1].Offset + bar.Tabs[1].Width / 2,
                            (bar.BarRect.Min.y + bar.BarRect.Max.y) / 2};
        io.AddMousePosEvent(target.x, target.y);
        frame();
        // The pointer must stay valid: if the bar was recreated the struct
        // address changes even when the ID survives, so resolve again.
        views = find_views();
        if (!views) throw std::runtime_error("View tab bar vanished before the click");
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
        bar = *find_views();
        if (bar.SelectedTabId != expected) throw std::runtime_error("File tab did not activate");
        io.DisplaySize = ImVec2(640, 480);
        frame();
        if (ImGui::GetDrawData()->TotalVtxCount == 0) throw std::runtime_error("File page is blank");
        test_identity_cleared_on_disconnect(font);
        if (argc > 1) {
            if (!glfwInit()) throw std::runtime_error("GLFW initialization failed");
            glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
            glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
            glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifdef __APPLE__
            glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif
            auto* window = glfwCreateWindow(640, 480, "File page test", nullptr, nullptr);
            if (!window) throw std::runtime_error("Test window creation failed");
            glfwMakeContextCurrent(window);
            ImGui_ImplOpenGL3_Init("#version 150");
            ImGui_ImplOpenGL3_NewFrame();
            frame();
            int width, height;
            glfwGetFramebufferSize(window, &width, &height);
            glViewport(0, 0, width, height);
            glClear(GL_COLOR_BUFFER_BIT);
            ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
            glPixelStorei(GL_PACK_ALIGNMENT, 1);
            std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 3);
            glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
            std::ofstream image(argv[1], std::ios::binary);
            image << "P6\n" << width << ' ' << height << "\n255\n";
            for (int row = height - 1; row >= 0; --row)
                image.write(reinterpret_cast<const char*>(pixels.data() + static_cast<size_t>(row) * width * 3), width * 3);
            if (!image) throw std::runtime_error("Screenshot write failed");
            ImGui_ImplOpenGL3_Shutdown();
            glfwDestroyWindow(window);
            glfwTerminate();
        }
        std::cout << "File tab interaction and small-window rendering passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    ImGui::DestroyContext();
    return result;
}
