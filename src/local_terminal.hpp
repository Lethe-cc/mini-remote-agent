#pragma once

#include <memory>
#include <optional>
#include <string>

namespace mrc {
enum class LocalShell { PowerShell, Wsl };

class LocalTerminal {
public:
    LocalTerminal();
    ~LocalTerminal();
    LocalTerminal(const LocalTerminal&) = delete;
    LocalTerminal& operator=(const LocalTerminal&) = delete;

    bool start(LocalShell shell, int rows, int columns, std::string& error);
    void stop();
    bool running() const;
    std::optional<unsigned long> exit_code() const;
    bool send(std::string text);
    bool resize(int rows, int columns, std::string& error);
    std::string take_output();
    std::string take_error();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}
