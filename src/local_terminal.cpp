#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif

#include "local_terminal.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <vector>
#endif

namespace mrc {
struct LocalTerminal::Impl {
#ifdef _WIN32
    using CreateConsole = HRESULT (WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
    using ResizeConsole = HRESULT (WINAPI*)(HPCON, COORD);
    using CloseConsole = void (WINAPI*)(HPCON);
    CreateConsole create{};
    ResizeConsole resize{};
    CloseConsole close{};
    HPCON console{};
    HANDLE input{};
    HANDLE output{};
    HANDLE console_input{};
    HANDLE console_output{};
    HANDLE process{};
    HANDLE job{};
    std::thread reader;
    std::thread writer;
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::string> input_queue;
    size_t input_size{};
    std::string output_queue;
    std::string io_error;
    bool stopping{};
#endif
};

LocalTerminal::LocalTerminal() : impl_(std::make_unique<Impl>()) {}
LocalTerminal::~LocalTerminal() { stop(); }

#ifdef _WIN32
namespace {
void close_handle(HANDLE& handle) {
    if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = nullptr;
}
std::string windows_error(const char* operation, unsigned long code) {
    return std::string(operation) + " (Windows error " + std::to_string(code) + ")";
}
std::wstring wide_text(const std::string& value) {
    if (value.empty()) return {};
    if (value.find('\0') != std::string::npos) throw std::runtime_error("WSL distribution name contains a NUL character");
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!size) throw std::runtime_error(windows_error("Invalid UTF-8 distribution name", GetLastError()));
    std::wstring result(static_cast<size_t>(size), L'\0');
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size))
        throw std::runtime_error(windows_error("Cannot convert distribution name", GetLastError()));
    return result;
}
std::string utf8_text(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!size) throw std::runtime_error(windows_error("Invalid WSL distribution name", GetLastError()));
    std::string result(static_cast<size_t>(size), '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr))
        throw std::runtime_error(windows_error("Cannot convert WSL distribution name", GetLastError()));
    return result;
}
std::wstring quote_argument(const std::wstring& value) {
    if (!value.empty() && value.find_first_of(L" \t\"") == std::wstring::npos) return value;
    std::wstring result = L"\"";
    size_t slashes = 0;
    for (const wchar_t ch : value) {
        if (ch == L'\\') { ++slashes; continue; }
        result.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        result += ch;
    }
    result.append(slashes * 2, L'\\');
    return result + L"\"";
}
COORD dimensions(int rows, int columns) {
    return {static_cast<SHORT>(std::clamp(columns, 2, 500)),
            static_cast<SHORT>(std::clamp(rows, 2, 300))};
}
}
#endif

WslDistributions installed_wsl_distributions() {
    WslDistributions result;
#ifdef _WIN32
    HKEY root{};
    const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &root);
    if (opened == ERROR_FILE_NOT_FOUND) return result;
    if (opened != ERROR_SUCCESS) { result.error = windows_error("Cannot list WSL distributions", opened); return result; }
    for (DWORD index = 0;; ++index) {
        wchar_t key_name[256]{};
        DWORD length = static_cast<DWORD>(std::size(key_name));
        const auto status = RegEnumKeyExW(root, index, key_name, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) { result.error = windows_error("Cannot list WSL distributions", status); break; }
        HKEY key{};
        const auto key_status = RegOpenKeyExW(root, key_name, 0, KEY_READ, &key);
        if (key_status != ERROR_SUCCESS) { result.error = windows_error("Cannot read a WSL distribution", key_status); continue; }
        DWORD type = 0, bytes = 0;
        auto value_status = RegQueryValueExW(key, L"DistributionName", nullptr, &type, nullptr, &bytes);
        if (value_status == ERROR_SUCCESS && type == REG_SZ && bytes >= sizeof(wchar_t) && bytes <= 65536 && bytes % sizeof(wchar_t) == 0) {
            std::wstring name(bytes / sizeof(wchar_t), L'\0');
            value_status = RegQueryValueExW(key, L"DistributionName", nullptr, &type, reinterpret_cast<BYTE*>(name.data()), &bytes);
            while (!name.empty() && name.back() == L'\0') name.pop_back();
            if (value_status == ERROR_SUCCESS && !name.empty() && name.find(L'\0') == std::wstring::npos) {
                try { result.names.push_back(utf8_text(name)); }
                catch (const std::exception& exception) { result.error = exception.what(); }
            }
        }
        if (value_status != ERROR_SUCCESS && value_status != ERROR_FILE_NOT_FOUND)
            result.error = windows_error("Cannot read a WSL distribution", value_status);
        RegCloseKey(key);
    }
    RegCloseKey(root);
    std::sort(result.names.begin(), result.names.end());
    result.names.erase(std::unique(result.names.begin(), result.names.end()), result.names.end());
#endif
    return result;
}

bool LocalTerminal::start(LocalShell shell, int rows, int columns, const std::string& distribution, std::string& error) {
    stop();
#ifdef _WIN32
    std::wstring distribution_name;
    try { distribution_name = wide_text(distribution); }
    catch (const std::exception& exception) { error = exception.what(); return false; }
    auto& p = *impl_;
    const HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    p.create = std::bit_cast<Impl::CreateConsole>(GetProcAddress(kernel, "CreatePseudoConsole"));
    p.resize = std::bit_cast<Impl::ResizeConsole>(GetProcAddress(kernel, "ResizePseudoConsole"));
    p.close = std::bit_cast<Impl::CloseConsole>(GetProcAddress(kernel, "ClosePseudoConsole"));
    if (!p.create || !p.resize || !p.close) {
        error = "Local terminals require Windows 10 version 1809 or later (ConPTY).";
        return false;
    }
    if (!CreatePipe(&p.console_input, &p.input, nullptr, 0) ||
        !CreatePipe(&p.output, &p.console_output, nullptr, 0)) {
        const auto code = GetLastError();
        stop();
        error = windows_error("Cannot create local terminal pipes", code);
        return false;
    }
    const HRESULT created = p.create(dimensions(rows, columns), p.console_input, p.console_output, 0, &p.console);
    if (FAILED(created)) {
        stop();
        error = windows_error("Cannot create local terminal", static_cast<unsigned long>(created));
        return false;
    }
    p.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!p.job || !SetInformationJobObject(p.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        const auto code = GetLastError(); stop();
        error = windows_error("Cannot create local terminal process job", code);
        return false;
    }
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<unsigned char> attributes(size);
    auto* list = reinterpret_cast<PPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!size || !InitializeProcThreadAttributeList(list, 1, 0, &size)) {
        const auto code = GetLastError(); stop();
        error = windows_error("Cannot initialize local terminal process attributes", code);
        return false;
    }
    if (!UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE,
                                   p.console, sizeof(p.console), nullptr, nullptr)) {
        const auto code = GetLastError(); DeleteProcThreadAttributeList(list); stop();
        error = windows_error("Cannot attach local terminal", code);
        return false;
    }
    wchar_t system[MAX_PATH + 1]{};
    const UINT length = GetSystemDirectoryW(system, MAX_PATH);
    if (!length || length >= MAX_PATH) {
        const auto code = GetLastError(); DeleteProcThreadAttributeList(list); stop();
        error = windows_error("Cannot locate Windows system directory", code);
        return false;
    }
    const std::wstring executable = std::wstring(system) +
        (shell == LocalShell::PowerShell ? L"\\WindowsPowerShell\\v1.0\\powershell.exe" : L"\\wsl.exe");
    std::wstring command = L"\"" + executable + L"\"" +
        (shell == LocalShell::PowerShell ? L" -NoLogo" : L"");
    if (shell == LocalShell::Wsl && !distribution_name.empty())
        command += L" --distribution " + quote_argument(distribution_name);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    // Prevent redirected handles from the host from replacing ConPTY's console handles.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = INVALID_HANDLE_VALUE;
    startup.StartupInfo.hStdOutput = INVALID_HANDLE_VALUE;
    startup.StartupInfo.hStdError = INVALID_HANDLE_VALUE;
    startup.lpAttributeList = list;
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED,
        nullptr, nullptr, &startup.StartupInfo, &process);
    const auto code = started ? ERROR_SUCCESS : GetLastError();
    DeleteProcThreadAttributeList(list);
    close_handle(p.console_input); close_handle(p.console_output);
    if (!started) {
        stop();
        error = windows_error(shell == LocalShell::PowerShell ? "Cannot start PowerShell" : "Cannot start WSL", code);
        return false;
    }
    p.process = process.hProcess;
    if (!AssignProcessToJobObject(p.job, p.process)) {
        const auto assign_error = GetLastError();
        TerminateProcess(p.process, 1); CloseHandle(process.hThread); stop();
        error = windows_error("Cannot isolate local terminal process", assign_error);
        return false;
    }
    p.stopping = false;
    try {
        p.reader = std::thread([&p] {
            char buffer[8192];
            for (;;) {
                DWORD count = 0;
                if (!ReadFile(p.output, buffer, sizeof(buffer), &count, nullptr)) {
                    const auto code = GetLastError();
                    std::lock_guard lock(p.mutex);
                    if (!p.stopping && code != ERROR_BROKEN_PIPE)
                        p.io_error = windows_error("Local terminal output failed", code);
                    break;
                }
                if (!count) break;
                std::unique_lock lock(p.mutex);
                p.wake.wait(lock, [&] { return p.stopping || p.output_queue.size() < 4 * 1024 * 1024; });
                if (!p.stopping) p.output_queue.append(buffer, count);
            }
        });
        p.writer = std::thread([&p] {
            for (;;) {
                std::string text;
                {
                    std::unique_lock lock(p.mutex);
                    p.wake.wait(lock, [&] { return p.stopping || !p.input_queue.empty(); });
                    if (p.stopping) break;
                    text = std::move(p.input_queue.front());
                    p.input_queue.pop_front();
                    p.input_size -= text.size();
                }
                size_t offset = 0;
                while (offset < text.size()) {
                    DWORD written = 0;
                    if (!WriteFile(p.input, text.data() + offset, static_cast<DWORD>(text.size() - offset), &written, nullptr) || !written) {
                        const auto code = GetLastError();
                        std::lock_guard lock(p.mutex);
                        if (!p.stopping) p.io_error = windows_error("Local terminal input failed", code);
                        return;
                    }
                    offset += written;
                }
            }
        });
    } catch (const std::exception& exception) {
        CloseHandle(process.hThread);
        stop();
        error = std::string("Cannot start local terminal I/O threads: ") + exception.what();
        return false;
    }
    if (ResumeThread(process.hThread) == static_cast<DWORD>(-1)) {
        const auto resume_error = GetLastError(); CloseHandle(process.hThread); stop();
        error = windows_error("Cannot start local terminal process", resume_error);
        return false;
    }
    CloseHandle(process.hThread);
    error.clear();
    return true;
#else
    (void)shell; (void)rows; (void)columns; (void)distribution;
    error = "Local PowerShell and WSL terminals are supported on Windows only.";
    return false;
#endif
}

void LocalTerminal::stop() {
#ifdef _WIN32
    auto& p = *impl_;
    {
        std::lock_guard lock(p.mutex);
        p.stopping = true;
    }
    p.wake.notify_all();
    if (p.job) TerminateJobObject(p.job, 1);
    if (p.console) { p.close(p.console); p.console = nullptr; }
    if (p.writer.joinable()) p.writer.join();
    if (p.reader.joinable()) p.reader.join();
    close_handle(p.console_input); close_handle(p.console_output);
    close_handle(p.input); close_handle(p.output); close_handle(p.process); close_handle(p.job);
    std::lock_guard lock(p.mutex);
    p.input_queue.clear(); p.input_size = 0; p.output_queue.clear(); p.io_error.clear();
#endif
}

bool LocalTerminal::running() const {
#ifdef _WIN32
    return impl_->process && WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
#else
    return false;
#endif
}
std::optional<unsigned long> LocalTerminal::exit_code() const {
#ifdef _WIN32
    if (!impl_->process || WaitForSingleObject(impl_->process, 0) != WAIT_OBJECT_0) return std::nullopt;
    DWORD code = 0;
    if (GetExitCodeProcess(impl_->process, &code)) return code;
#endif
    return std::nullopt;
}
bool LocalTerminal::send(std::string text) {
#ifdef _WIN32
    auto& p = *impl_;
    std::lock_guard lock(p.mutex);
    if (p.stopping || !p.process || text.size() > 1024 * 1024 - p.input_size) return false;
    p.input_size += text.size(); p.input_queue.push_back(std::move(text)); p.wake.notify_all();
    return true;
#else
    (void)text; return false;
#endif
}
bool LocalTerminal::resize(int rows, int columns, std::string& error) {
#ifdef _WIN32
    if (!impl_->console) return true;
    const HRESULT result = impl_->resize(impl_->console, dimensions(rows, columns));
    if (FAILED(result)) {
        error = windows_error("Cannot resize local terminal", static_cast<unsigned long>(result));
        return false;
    }
    return true;
#else
    (void)rows; (void)columns; (void)error; return false;
#endif
}
std::string LocalTerminal::take_output() {
#ifdef _WIN32
    auto& p = *impl_;
    std::lock_guard lock(p.mutex);
    auto result = std::exchange(p.output_queue, {});
    p.wake.notify_all();
    return result;
#else
    return {};
#endif
}
std::string LocalTerminal::take_error() {
#ifdef _WIN32
    std::lock_guard lock(impl_->mutex);
    return std::exchange(impl_->io_error, {});
#else
    return {};
#endif
}

struct AsyncLocalTerminal::State {
    std::mutex mutex;
    std::condition_variable wake;
    bool stop_requested{};
    LocalTerminalSnapshot snapshot;
    std::deque<std::string> input;
    size_t input_size{};
    std::optional<std::pair<int, int>> size;
    std::string output;
};

AsyncLocalTerminal::AsyncLocalTerminal(LocalShell shell, int rows, int columns, std::string distribution, Factory factory)
    : state_(std::make_shared<State>()) {
    if (!factory) factory = [] { return std::make_unique<LocalTerminal>(); };
    const auto state = state_;
    try {
        std::thread([state, shell, rows, columns, distribution = std::move(distribution), factory = std::move(factory)]() mutable {
            std::unique_ptr<LocalTerminalBackend> backend;
            try {
                backend = factory();
                if (!backend) throw std::runtime_error("Cannot create local terminal backend");
                std::string error;
                const bool started = backend->start(shell, rows, columns, distribution, error);
                {
                    std::lock_guard lock(state->mutex);
                    if (!state->stop_requested) {
                        state->snapshot.state = started ? LocalTerminalState::Running : LocalTerminalState::Failed;
                        if (!started) state->snapshot.error = error.empty() ? "Local terminal failed to start" : std::move(error);
                    }
                }
                if (started) {
                    for (;;) {
                        std::deque<std::string> input;
                        std::optional<std::pair<int, int>> size;
                        bool poll_output = false;
                        {
                            std::unique_lock lock(state->mutex);
                            state->wake.wait_for(lock, std::chrono::milliseconds(20), [&] {
                                return state->stop_requested || !state->input.empty() || state->size.has_value();
                            });
                            if (state->stop_requested) break;
                            input.swap(state->input);
                            state->input_size = 0;
                            size = std::exchange(state->size, {});
                            poll_output = state->output.size() < 4 * 1024 * 1024;
                        }
                        if (size && !backend->resize(size->first, size->second, error)) {
                            std::lock_guard lock(state->mutex);
                            state->snapshot.error = error.empty() ? "Local terminal resize failed" : error;
                        }
                        for (auto& text : input) {
                            if (!backend->send(std::move(text))) {
                                std::lock_guard lock(state->mutex);
                                state->snapshot.error = "Local terminal input queue is full or unavailable";
                                break;
                            }
                        }
                        auto output = poll_output ? backend->take_output() : std::string{};
                        auto io_error = backend->take_error();
                        const bool running = backend->running();
                        const auto exit_code = running ? std::optional<unsigned long>{} : backend->exit_code();
                        {
                            std::lock_guard lock(state->mutex);
                            state->output += output;
                            if (!io_error.empty()) state->snapshot.error = std::move(io_error);
                            if (!running && state->snapshot.state == LocalTerminalState::Running) {
                                state->snapshot.state = LocalTerminalState::Exited;
                                state->snapshot.exit_code = exit_code;
                            }
                        }
                    }
                }
            } catch (const std::exception& exception) {
                std::lock_guard lock(state->mutex);
                if (!state->stop_requested) {
                    state->snapshot.state = LocalTerminalState::Failed;
                    state->snapshot.error = exception.what();
                }
            }
            if (backend) backend->stop();
        }).detach();
    } catch (const std::exception& exception) {
        std::lock_guard lock(state_->mutex);
        state_->snapshot.state = LocalTerminalState::Failed;
        state_->snapshot.error = std::string("Cannot start local terminal worker: ") + exception.what();
    }
}
AsyncLocalTerminal::~AsyncLocalTerminal() { stop(); }
void AsyncLocalTerminal::stop() {
    std::lock_guard lock(state_->mutex);
    state_->stop_requested = true;
    state_->snapshot.state = LocalTerminalState::Stopped;
    state_->wake.notify_all();
}
LocalTerminalSnapshot AsyncLocalTerminal::take_snapshot() {
    std::lock_guard lock(state_->mutex);
    auto snapshot = state_->snapshot;
    state_->snapshot.error.clear();
    return snapshot;
}
bool AsyncLocalTerminal::send(std::string text) {
    std::lock_guard lock(state_->mutex);
    if (state_->stop_requested ||
        (state_->snapshot.state != LocalTerminalState::Starting && state_->snapshot.state != LocalTerminalState::Running) ||
        text.size() > 1024 * 1024 - state_->input_size) return false;
    state_->input_size += text.size();
    state_->input.push_back(std::move(text));
    state_->wake.notify_all();
    return true;
}
void AsyncLocalTerminal::resize(int rows, int columns) {
    std::lock_guard lock(state_->mutex);
    if (state_->stop_requested) return;
    state_->size = std::make_pair(rows, columns);
    state_->wake.notify_all();
}
std::string AsyncLocalTerminal::take_output() {
    std::lock_guard lock(state_->mutex);
    constexpr size_t frame_limit = 32 * 1024;
    if (state_->output.size() <= frame_limit) return std::exchange(state_->output, {});
    auto output = state_->output.substr(0, frame_limit);
    state_->output.erase(0, frame_limit);
    return output;
}
}
