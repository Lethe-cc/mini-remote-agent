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
#include <condition_variable>
#include <deque>
#include <mutex>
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
COORD dimensions(int rows, int columns) {
    return {static_cast<SHORT>(std::clamp(columns, 2, 500)),
            static_cast<SHORT>(std::clamp(rows, 2, 300))};
}
}
#endif

bool LocalTerminal::start(LocalShell shell, int rows, int columns, std::string& error) {
    stop();
#ifdef _WIN32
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
    (void)shell; (void)rows; (void)columns;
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
}
