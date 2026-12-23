#include "local_terminal.hpp"

#include <chrono>
#include <condition_variable>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {
struct Gate {
    std::mutex mutex;
    std::condition_variable wake;
    bool block_start{};
    bool block_resize{};
    bool start_entered{};
    bool fail_start{};
    bool resize_entered{};
    bool released{};
    bool stopped{};
    std::string output;
};
class DelayedBackend : public mrc::LocalTerminalBackend {
public:
    explicit DelayedBackend(std::shared_ptr<Gate> gate) : gate_(std::move(gate)) {}
    bool start(mrc::LocalShell, int, int, const std::string&, std::string& error) override {
        std::unique_lock lock(gate_->mutex);
        gate_->start_entered = true;
        gate_->wake.notify_all();
        gate_->wake.wait(lock, [&] { return !gate_->block_start || gate_->released; });
        if (gate_->fail_start) { error = "Simulated WSL startup failure"; return false; }
        return true;
    }
    void stop() override {
        std::lock_guard lock(gate_->mutex);
        gate_->stopped = true;
        gate_->wake.notify_all();
    }
    bool running() const override { return true; }
    std::optional<unsigned long> exit_code() const override { return {}; }
    bool send(std::string) override { return true; }
    bool resize(int, int, std::string&) override {
        std::unique_lock lock(gate_->mutex);
        gate_->resize_entered = true;
        gate_->wake.notify_all();
        gate_->wake.wait(lock, [&] { return !gate_->block_resize || gate_->released; });
        return true;
    }
    std::string take_output() override {
        std::lock_guard lock(gate_->mutex);
        return std::exchange(gate_->output, {});
    }
    std::string take_error() override { return {}; }
private:
    std::shared_ptr<Gate> gate_;
};

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void test_nonblocking_lifecycle(bool delay_start) {
    const auto gate = std::make_shared<Gate>();
    gate->block_start = delay_start;
    gate->block_resize = !delay_start;
    struct Release {
        std::shared_ptr<Gate> gate;
        ~Release() {
            std::lock_guard lock(gate->mutex);
            gate->released = true;
            gate->wake.notify_all();
        }
    } release{gate};
    const auto before = std::chrono::steady_clock::now();
    auto terminal = std::make_unique<mrc::AsyncLocalTerminal>(
        mrc::LocalShell::Wsl, 24, 80, "",
        [gate] { return std::make_unique<DelayedBackend>(gate); });
    require(std::chrono::steady_clock::now() - before < std::chrono::seconds(1), "Starting blocked the UI");
    {
        std::unique_lock lock(gate->mutex);
        require(gate->wake.wait_for(lock, std::chrono::seconds(5), [&] { return gate->start_entered; }), "Worker did not start");
    }
    if (delay_start) {
        require(terminal->take_snapshot().state == mrc::LocalTerminalState::Starting, "Slow start was not reported");
        require(terminal->send("queued input"), "Input during startup was not queued");
    } else {
        terminal->resize(30, 100);
        std::unique_lock lock(gate->mutex);
        require(gate->wake.wait_for(lock, std::chrono::seconds(5), [&] { return gate->resize_entered; }), "Worker did not resize");
    }
    const auto before_stop = std::chrono::steady_clock::now();
    terminal->stop();
    terminal.reset();
    require(std::chrono::steady_clock::now() - before_stop < std::chrono::seconds(1), "Closing blocked the UI");
    {
        std::unique_lock lock(gate->mutex);
        gate->released = true;
        gate->wake.notify_all();
        require(gate->wake.wait_for(lock, std::chrono::seconds(5), [&] { return gate->stopped; }), "Closed session was not cleaned up");
    }
}
void test_start_failure() {
    const auto gate = std::make_shared<Gate>();
    gate->fail_start = true;
    mrc::AsyncLocalTerminal terminal(mrc::LocalShell::Wsl, 24, 80, "missing",
        [gate] { return std::make_unique<DelayedBackend>(gate); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto snapshot = terminal.take_snapshot();
        if (snapshot.state == mrc::LocalTerminalState::Failed) {
            require(snapshot.error == "Simulated WSL startup failure", "Startup failure was not reported");
            require(!terminal.send("input"), "Failed terminal accepted input");
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Startup failure was not delivered");
}
void test_output_budget() {
    const auto gate = std::make_shared<Gate>();
    const std::string expected(100000, 'x');
    gate->output = expected;
    mrc::AsyncLocalTerminal terminal(mrc::LocalShell::Wsl, 24, 80, "",
        [gate] { return std::make_unique<DelayedBackend>(gate); });
    std::string output;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (output.size() < expected.size() && std::chrono::steady_clock::now() < deadline) {
        auto chunk = terminal.take_output();
        require(chunk.size() <= 32 * 1024, "One UI frame received excessive terminal output");
        output += chunk;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    require(output == expected, "Budgeted terminal output lost or reordered data");
    terminal.stop();
    std::unique_lock lock(gate->mutex);
    require(gate->wake.wait_for(lock, std::chrono::seconds(5), [&] { return gate->stopped; }), "Output test did not clean up");
}
void wait_for(mrc::LocalTerminal& terminal, std::string& output, const std::string& needle) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline) {
        output += terminal.take_output();
        if (output.find(needle) != std::string::npos) return;
        if (!terminal.running()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    throw std::runtime_error("Local terminal did not produce expected output: " + needle + "\n" + output);
}
}

int main(int argc, char** argv) {
    try {
        if (argc > 1 && std::string(argv[1]) == "--wsl-missing") {
            mrc::LocalTerminal wsl;
            std::string error, output;
            if (!wsl.start(mrc::LocalShell::Wsl, 24, 80, "mrc-test-no-such-distribution-74f9", error))
                throw std::runtime_error(error);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (wsl.running() && std::chrono::steady_clock::now() < deadline) {
                output += wsl.take_output();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
            require(!wsl.running(), "Invalid WSL distribution did not exit");
            require(wsl.exit_code() && *wsl.exit_code() != 0, "Invalid WSL distribution did not report failure");
            std::cout << "Missing WSL distribution returned a nonzero exit status\n";
            return 0;
        }
        if (argc > 1 && (std::string(argv[1]) == "--wsl" || std::string(argv[1]) == "--wsl-immediate")) {
            mrc::LocalTerminal wsl;
            std::string error, output;
            const auto start = std::chrono::steady_clock::now();
            const std::string distribution = argc > 2 ? argv[2] : "";
            std::cout << "Distribution argument: [" << distribution << "]\n" << std::flush;
            if (!wsl.start(mrc::LocalShell::Wsl, 24, 80, distribution, error)) throw std::runtime_error(error);
            std::cout << "WSL start returned after " << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s\n" << std::flush;
            if (std::string(argv[1]) == "--wsl-immediate") {
                const auto before_resize = std::chrono::steady_clock::now();
                if (!wsl.resize(31, 100, error)) throw std::runtime_error(error);
                std::cout << "Immediate resize returned after " << std::chrono::duration<double>(std::chrono::steady_clock::now() - before_resize).count() << " s\n" << std::flush;
            }
            require(wsl.send("printf 'WSL-%s\\n' 'MRC-OK'\r"), "Cannot send WSL command");
            wait_for(wsl, output, "WSL-MRC-OK");
            if (!distribution.empty()) {
                require(wsl.send("printf 'DISTRO=%s\\n' \"$WSL_DISTRO_NAME\"\r"), "Cannot query WSL distribution");
                wait_for(wsl, output, "DISTRO=" + distribution);
            }
            if (!wsl.resize(31, 100, error)) throw std::runtime_error(error);
            require(wsl.send("stty size\r"), "Cannot send WSL size check");
            wait_for(wsl, output, "31 100");
            wsl.stop();
            std::cout << "WSL interaction and resize passed\n";
            return 0;
        }
        test_nonblocking_lifecycle(true);
        test_nonblocking_lifecycle(false);
        test_start_failure();
        test_output_budget();
        mrc::LocalTerminal first, second;
        std::string error, first_output, second_output;
        if (!first.start(mrc::LocalShell::PowerShell, 24, 80, "", error)) throw std::runtime_error(error);
        if (!second.start(mrc::LocalShell::PowerShell, 24, 80, "", error)) throw std::runtime_error(error);
        require(first.send("Write-Output ('FIRST' + [char]0x4e2d + [char]0x6587 + 'END')\r"), "Cannot send to first terminal");
        require(second.send("Write-Output ('SECOND' + '-MARKER')\r"), "Cannot send to second terminal");
        wait_for(first, first_output, "FIRST\xe4\xb8\xad\xe6\x96\x87" "END");
        wait_for(second, second_output, "SECOND-MARKER");
        require(first.send("Write-Output ('INPUT-' + '\xe4\xb8\xad\xe6\x96\x87')\r"), "Cannot send Unicode input");
        wait_for(first, first_output, "INPUT-\xe4\xb8\xad\xe6\x96\x87");
        require(first_output.find("SECOND-MARKER") == std::string::npos &&
                second_output.find("FIRST\xe4\xb8\xad\xe6\x96\x87" "END") == std::string::npos,
                "Local sessions are not isolated");
        if (!first.resize(31, 100, error)) throw std::runtime_error(error);
        require(first.send("Write-Output ('WIDTH=' + $Host.UI.RawUI.WindowSize.Width)\r"), "Cannot send resize check");
        wait_for(first, first_output, "WIDTH=100");
        second.stop();
        require(first.running(), "Closing second terminal stopped first");
        require(first.send("Write-Output ('STILL' + '-RUNNING')\r"), "Cannot send after closing second terminal");
        wait_for(first, first_output, "STILL-RUNNING");
        require(first.send("exit\r"), "Cannot send exit");
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (first.running() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        require(!first.running(), "PowerShell did not exit");
        require(first.exit_code() && *first.exit_code() == 0, "PowerShell exit code was not reported");
        first.stop();
        std::cout << "ConPTY PowerShell interaction, Unicode, resize, isolation and exit passed\n";
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << exception.what() << '\n';
        return 1;
    }
}
