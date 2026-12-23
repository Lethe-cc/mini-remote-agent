#include "local_terminal.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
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
        if (argc > 1 && std::string(argv[1]) == "--wsl") {
            mrc::LocalTerminal wsl;
            std::string error, output;
            if (!wsl.start(mrc::LocalShell::Wsl, 24, 80, error)) throw std::runtime_error(error);
            require(wsl.send("printf 'WSL-%s\\n' 'MRC-OK'\r"), "Cannot send WSL command");
            wait_for(wsl, output, "WSL-MRC-OK");
            if (!wsl.resize(31, 100, error)) throw std::runtime_error(error);
            require(wsl.send("stty size\r"), "Cannot send WSL size check");
            wait_for(wsl, output, "31 100");
            wsl.stop();
            std::cout << "WSL interaction and resize passed\n";
            return 0;
        }
        mrc::LocalTerminal first, second;
        std::string error, first_output, second_output;
        if (!first.start(mrc::LocalShell::PowerShell, 24, 80, error)) throw std::runtime_error(error);
        if (!second.start(mrc::LocalShell::PowerShell, 24, 80, error)) throw std::runtime_error(error);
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
