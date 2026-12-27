#pragma once

#include "remote.hpp"
#include "terminal.hpp"
#include "font_catalog.hpp"
#include "local_terminal.hpp"
#include <imgui.h>
#include <array>
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace mrc {
// Builds the terminal font and the glyph ranges it bakes. Monospace faces such as
// Menlo carry no Han glyphs, so a CJK font is merged in; without that merge Chinese
// remote output renders as fallback boxes. Prompts from starship and powerlevel10k
// also use private-use-area icons and symbol blocks, so those ranges are requested
// and an installed icon font is merged when one is found. Both are declared here so
// the ranges and the resulting coverage can be checked by tests.
ImFont* load_terminal_font();
ImFont* load_terminal_font(const std::string& font_path, float size = 17.f);
const ImWchar* terminal_glyph_ranges(ImFontAtlas* atlas);
struct AppearanceSettings {
    std::string terminal_font_path;
    float ui_scale{1.f};
    float terminal_font_size{17.f};
};
AppearanceSettings load_appearance_settings(const std::filesystem::path& config_dir);
void save_appearance_settings(const std::filesystem::path& config_dir, const AppearanceSettings& settings);
class LocalDirectory {
public:
    struct Result {
        uint64_t id{};
        std::filesystem::path path;
        std::vector<FileEntry> entries;
        std::string error;
    };
    LocalDirectory();
    ~LocalDirectory();
    uint64_t request(std::filesystem::path path);
    std::optional<Result> poll();
private:
    void worker(std::stop_token stop);
    std::mutex mutex_;
    std::condition_variable_any wake_;
    std::optional<Result> pending_;
    std::optional<Result> result_;
    std::atomic<uint64_t> generation_{};
    std::jthread thread_;
};

class Session {
public:
    explicit Session(ImFont* terminal_font, std::optional<LocalShell> local_shell = std::nullopt,
                     std::string distribution = {});
    void draw();
    void apply_pending_font();
    // Connection lifecycle, shared by the dialog buttons and the remote event
    // handling. A closed connection forgets the entered host and username.
    bool connect();
    void disconnect();
    bool connected() const { return terminal_connected_ || files_connected_; }
    std::string host() const {
        return local_shell_ ? (*local_shell_ == LocalShell::PowerShell ? "PowerShell" :
               (local_distribution_.empty() ? "WSL" : "WSL: " + local_distribution_)) : host_.data();
    }
    std::string username() const { return username_.data(); }
    std::string terminal_text() const { return terminal_.visible_text(scroll_); }
private:
    friend class App;
    void forget_identity();
    void clear_terminal_view();
    struct Transfer {
        FileJob job;
        std::string status{"Queued"};
        uint64_t completed{};
        uint64_t total{};
        bool finished{};
        std::chrono::steady_clock::time_point started{};
    };
    struct SavedConnection {
        std::string host;
        int port{22};
        std::string username;
        int authentication{};
        std::string key_path;
    };
    void events();
    void connection_dialog();
    void appearance_dialog();
    bool apply_terminal_font(const std::string& path);
    void apply_ui_scale();
    void terminal_view();
    void terminal_input();
    void files_view();
    void file_pane(bool remote);
    void transfer_view();
    void dialogs();
    void refresh_local(const std::filesystem::path& path = {});
    void refresh_remote(const std::string& path);
    void submit(FileJob job);
    void transfer(bool upload);
    void file_action(Operation operation, bool remote);
    void save_profile();
    void load_profile();
    void load_saved_connections();
    void save_saved_connections();
    void remember_connection();
    std::string selection_text() const;
    LocalDirectory local_directory_;
    Remote remote_;
    std::unique_ptr<AsyncLocalTerminal> local_terminal_;
    std::optional<LocalShell> local_shell_;
    std::string local_distribution_;
    std::chrono::steady_clock::time_point local_started_;
    bool local_output_visible_{};
    Terminal terminal_;
    ImFont* terminal_font_;
    std::filesystem::path config_dir_;
    std::string terminal_font_path_;
    std::optional<std::string> pending_font_path_;
    float terminal_font_size_{17.f};
    int font_size_percent_input_{17};
    std::optional<float> pending_font_size_;
    std::array<char, 4096> font_path_input_{};
    std::array<char, 128> font_filter_{};
    TerminalFontOptions font_options_;
    float ui_scale_{1.f};
    int ui_scale_percent_{100};
    std::vector<SavedConnection> saved_connections_;
    std::array<char, 256> host_{};
    std::array<char, 128> username_{};
    std::array<char, 256> password_{};
    std::array<char, 256> passphrase_{};
    std::array<char, 4096> key_{};
    int port_{22};
    int authentication_{};
    bool show_connection_{};
    bool show_appearance_{};
    // p_open pointers for the modal title bar close buttons. The *_handled_
    // flags mark dismissals that were a button click, so the fallback action
    // only runs for the cross, Escape and other external closes.
    bool connection_open_{};
    bool appearance_open_{};
    bool trust_open_{};
    bool trust_handled_{};
    bool replace_open_{};
    bool replace_handled_{};
    bool file_action_open_{};
    bool close_settings_dialog_{};
    bool terminal_connected_{};
    bool files_connected_{};
    // A tab whose connection dialog was dismissed without ever starting a
    // connect is dropped by App::draw instead of lingering as a dead tab.
    bool connected_once_{};
    bool discard_requested_{};
    std::string terminal_status_{"Disconnected"};
    std::string files_status_{"Disconnected"};
    std::string error_;
    std::deque<std::string> host_prompts_;
    std::deque<uint64_t> overwrite_prompts_;
    std::array<char, 4096> local_input_{};
    std::array<char, 4096> remote_input_{};
    std::filesystem::path local_path_;
    std::filesystem::path local_requested_path_;
    uint64_t local_listing_id_{};
    bool local_listing_{};
    std::string remote_path_{"."};
    std::vector<FileEntry> local_entries_;
    std::vector<FileEntry> remote_entries_;
    std::string local_selected_;
    std::string remote_selected_;
    uint64_t next_id_{1};
    uint64_t listing_id_{};
    bool listing_{};
    std::map<uint64_t, Transfer> transfers_;
    bool action_open_{};
    bool action_remote_{};
    FileJob action_;
    std::array<char, 256> action_name_{};
    int scroll_{};
    bool selected_{};
    int selection_start_{};
    int selection_end_{};
};

class App {
public:
    explicit App(ImFont* terminal_font);
    void draw();
    void apply_pending_font();
    bool connect();
    void disconnect();
    bool connected() const;
    size_t session_count() const { return tabs_.size(); }
    // Programmatic equivalent of clicking "+ New connection". Tests use it
    // because the tabless start page offers no stable click anchor; the click
    // path itself is covered by test_multiple_connection_tabs.
    void open_new_connection(bool with_dialog = true) { add_session(std::nullopt, {}, with_dialog); }
    std::string host() const;
    std::string username() const;
    std::string terminal_text() const;
private:
    struct Tab {
        uint64_t id;
        std::unique_ptr<Session> session;
    };
    void add_session(std::optional<LocalShell> local_shell = std::nullopt, std::string distribution = {},
                     bool open_connection = false, const Session::SavedConnection* preset = nullptr);
    void load_recent();
    void refresh_wsl_distributions();
    struct WslCatalog;
    std::shared_ptr<WslCatalog> wsl_catalog_;
    void synchronize_appearance();
    std::vector<Tab> tabs_;
    // Start-page shortcuts from saved_connections.txt; reloaded whenever the
    // tab list becomes empty so freshly remembered servers show up.
    std::vector<Session::SavedConnection> recent_;
    bool recent_dirty_{true};
    size_t active_tab_{};
    uint64_t next_tab_id_{};
    uint64_t select_tab_{};
    ImFont* terminal_font_;
};
}