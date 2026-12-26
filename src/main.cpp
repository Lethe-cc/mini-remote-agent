#include "app.hpp"
#include "window_icon_data.hpp"
#include <GLFW/glfw3.h>
#if __has_include(<backends/imgui_impl_glfw.h>)
#include <backends/imgui_impl_glfw.h>
#include <backends/imgui_impl_opengl3.h>
#else
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>
#endif
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <iostream>
#include <string_view>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "resource.h"
#endif

namespace {
#ifdef _WIN32
void set_window_icon(GLFWwindow* window) {
    constexpr int size = 64;
    HMODULE module = GetModuleHandle(nullptr);
    HRSRC resource = FindResource(module, MAKEINTRESOURCE(IDR_WINDOW_ICON), RT_RCDATA);
    HGLOBAL data = resource ? LoadResource(module, resource) : nullptr;
    auto* pixels = data ? static_cast<unsigned char*>(LockResource(data)) : nullptr;
    if (!pixels || SizeofResource(module, resource) != size * size * 4) {
        std::cerr << "Failed to load embedded window icon\n";
        return;
    }
    GLFWimage image{size, size, pixels};
    glfwSetWindowIcon(window, 1, &image);
}

template<class Function>
Function user32_function(const char* name) {
    const FARPROC address = GetProcAddress(GetModuleHandleW(L"user32.dll"), name);
    Function function{};
    static_assert(sizeof(function) == sizeof(address));
    std::memcpy(&function, &address, sizeof(function));
    return function;
}

void enable_windows_dpi_awareness() {
    using SetDpiContext = BOOL(WINAPI*)(HANDLE);
    const auto set_context = user32_function<SetDpiContext>("SetProcessDpiAwarenessContext");
    // The documented opaque handle for DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2.
    if (set_context && set_context(reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-4))))
        return;
    using SetDpiAware = BOOL(WINAPI*)();
    const auto set_aware = user32_function<SetDpiAware>("SetProcessDPIAware");
    if (set_aware) set_aware();
}
#endif

#ifdef _WIN32
void update_dpi_scale(GLFWwindow* window, float& previous_scale) {
    float x_scale = 1.f, y_scale = 1.f;
    glfwGetWindowContentScale(window, &x_scale, &y_scale);
    const float scale = std::isfinite(x_scale) && std::isfinite(y_scale) &&
                        x_scale > 0.f && y_scale > 0.f ? (x_scale + y_scale) * 0.5f : 1.f;
    if (std::abs(scale - previous_scale) < 0.01f) return;
    auto& style = ImGui::GetStyle();
    style.ScaleAllSizes(scale / previous_scale);
    style.FontScaleDpi = scale;
    previous_scale = scale;
}
#endif

void style() {
    ImGui::StyleColorsLight();
    auto& style = ImGui::GetStyle();
    style.WindowRounding = 0;
    style.ChildRounding = 0;
    style.FrameRounding = 3;
    style.PopupRounding = 4;
    style.GrabRounding = 2;
    style.WindowPadding = ImVec2(12, 10);
    style.FramePadding = ImVec2(8, 5);
    style.ItemSpacing = ImVec2(8, 7);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.94f, 0.96f, 0.95f, 1);
    style.Colors[ImGuiCol_Button] = ImVec4(0.77f, 0.85f, 0.82f, 1);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.60f, 0.77f, 0.70f, 1);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.42f, 0.65f, 0.56f, 1);
    style.Colors[ImGuiCol_Header] = ImVec4(0.65f, 0.82f, 0.75f, 1);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.71f, 0.85f, 0.79f, 1);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.51f, 0.72f, 0.64f, 1);
    style.Colors[ImGuiCol_Tab] = ImVec4(0.80f, 0.86f, 0.83f, 1);
    style.Colors[ImGuiCol_TabHovered] = ImVec4(0.62f, 0.79f, 0.72f, 1);
    style.Colors[ImGuiCol_TabActive] = ImVec4(0.68f, 0.82f, 0.75f, 1);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.08f, 0.42f, 0.30f, 1);
    style.Colors[ImGuiCol_PlotHistogram] = ImVec4(0.76f, 0.39f, 0.24f, 1);
}

struct RenderState {
    mrc::App* app;
#ifdef _WIN32
    float dpi_scale = 1.f;
#endif
};

void render_frame(GLFWwindow* window, RenderState& state) {
#ifdef _WIN32
    update_dpi_scale(window, state.dpi_scale);
#endif
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    state.app->draw();
    ImGui::Render();
    state.app->apply_pending_font();
    int width, height;
    glfwGetFramebufferSize(window, &width, &height);
    glViewport(0, 0, width, height);
    glClearColor(0.94f, 0.96f, 0.95f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    glfwSwapBuffers(window);
}
}
static int run_application(int argc, char** argv) {
    const bool smoke = argc > 1 && std::string_view(argv[1]) == "--smoke-test";
#ifdef _WIN32
    enable_windows_dpi_awareness();
#endif
    glfwSetErrorCallback([](int code, const char* message) { std::cerr << "GLFW " << code << ": " << message << '\n'; });
    if (!glfwInit()) return 1;
#ifdef _WIN32
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_TRUE);
#endif
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#ifndef _WIN32
    // The desktop environment resolves the taskbar/alt-tab icon from this id
    // via mini-remote-client.desktop; X11 uses it as WM_CLASS as well.
    glfwWindowHintString(GLFW_X11_CLASS_NAME, "mini-remote-client");
    glfwWindowHintString(GLFW_X11_INSTANCE_NAME, "mini-remote-client");
    glfwWindowHintString(GLFW_WAYLAND_APP_ID, "mini-remote-client");
#endif
#ifdef __APPLE__
    glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
#endif
    GLFWwindow* window = glfwCreateWindow(1180, 780, "Mini Remote Client", nullptr, nullptr);
    if (!window) { glfwTerminate(); return 1; }
#ifdef _WIN32
    set_window_icon(window);
#else
    // Wayland forbids client-side window icons (the compositor maps the app id
    // to a .desktop icon), and glfwSetWindowIcon would raise an error there.
    if (glfwGetPlatform() == GLFW_PLATFORM_X11) {
        GLFWimage image{static_cast<int>(mrc::window_icon_size),
                        static_cast<int>(mrc::window_icon_size),
                        const_cast<unsigned char*>(mrc::window_icon_rgba)};
        glfwSetWindowIcon(window, 1, &image);
    }
#endif
    glfwSetWindowSizeLimits(window, 640, 480, GLFW_DONT_CARE, GLFW_DONT_CARE);
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    auto* font = mrc::load_terminal_font();
    style();
    if (!ImGui_ImplGlfw_InitForOpenGL(window, true) || !ImGui_ImplOpenGL3_Init("#version 150")) return 1;
    int result = 0;
    try {
        mrc::App app(font);
        RenderState render_state{&app};
        glfwSetWindowUserPointer(window, &render_state);
#ifdef _WIN32
        // Windows can mark a window dirty without any input, so redraw from the
        // refresh callback there. Wayland delivers configure events through this
        // callback from inside glfwPollEvents, and each swap waits for a compositor
        // frame: one render per configure halves the frame rate while a corner is
        // being dragged. The main loop already redraws every frame, so skip it.
        glfwSetWindowRefreshCallback(window, [](GLFWwindow* refreshed_window) {
            auto* state = static_cast<RenderState*>(glfwGetWindowUserPointer(refreshed_window));
            if (state && state->app) render_frame(refreshed_window, *state);
        });
#endif
        int frames = 0;
        while (!glfwWindowShouldClose(window)) {
            glfwPollEvents();
            render_frame(window, render_state);
            if (smoke && ++frames >= 5) break;
            if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) glfwWaitEventsTimeout(0.1);
        }
    } catch (const std::exception& exception) { std::cerr << exception.what() << '\n'; result = 1; }
    ImGui_ImplOpenGL3_Shutdown(); ImGui_ImplGlfw_Shutdown(); ImGui::DestroyContext();
    glfwDestroyWindow(window); glfwTerminate();
    return result;
}
int main(int argc, char** argv) {
    return run_application(argc, argv);
}
#ifdef _WIN32
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR command_line, int) {
    char executable[] = "mini-remote-client";
    char* arguments[] = {executable, command_line};
    return run_application(*command_line ? 2 : 1, arguments);
}
#endif