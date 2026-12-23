#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mrc {
enum class LocalShell { PowerShell, Wsl };

struct WslDistributions {
    std::vector<std::string> names;
    std::string error;
};
WslDistributions installed_wsl_distributions();

class LocalTerminalBackend {
public:
    virtual ~LocalTerminalBackend() = default;
    virtual bool start(LocalShell shell, int rows, int columns, const std::string& distribution, std::string& error) = 0;
    virtual void stop() = 0;
    virtual bool running() const = 0;
    virtual std::optional<unsigned long> exit_code() const = 0;
    virtual bool send(std::string text) = 0;
    virtual bool resize(int rows, int columns, std::string& error) = 0;
    virtual std::string take_output() = 0;
    virtual std::string take_error() = 0;
};

class LocalTerminal : public LocalTerminalBackend {
public:
    LocalTerminal();
    ~LocalTerminal() override;
    LocalTerminal(const LocalTerminal&) = delete;
    LocalTerminal& operator=(const LocalTerminal&) = delete;

    bool start(LocalShell shell, int rows, int columns, const std::string& distribution, std::string& error) override;
    void stop() override;
    bool running() const override;
    std::optional<unsigned long> exit_code() const override;
    bool send(std::string text) override;
    bool resize(int rows, int columns, std::string& error) override;
    std::string take_output() override;
    std::string take_error() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

enum class LocalTerminalState { Starting, Running, Exited, Failed, Stopped };
struct LocalTerminalSnapshot {
    LocalTerminalState state{LocalTerminalState::Starting};
    std::optional<unsigned long> exit_code;
    std::string error;
};

class AsyncLocalTerminal {
public:
    using Factory = std::function<std::unique_ptr<LocalTerminalBackend>()>;
    AsyncLocalTerminal(LocalShell shell, int rows, int columns, std::string distribution = {}, Factory factory = {});
    ~AsyncLocalTerminal();
    AsyncLocalTerminal(const AsyncLocalTerminal&) = delete;
    AsyncLocalTerminal& operator=(const AsyncLocalTerminal&) = delete;
    void stop();
    LocalTerminalSnapshot take_snapshot();
    bool send(std::string text);
    void resize(int rows, int columns);
    std::string take_output();
private:
    struct State;
    std::shared_ptr<State> state_;
};
}
