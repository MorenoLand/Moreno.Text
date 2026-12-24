#pragma once
// A shell running in a pseudo terminal. Reading and writing happen on their own threads, so nothing here waits for the shell.
#include <functional>
#include <memory>
#include <string>
#include <string_view>

class Pty {
public:
    // `wake` is called from another thread when there is new output to take, or when the shell has ended.
    static std::unique_ptr<Pty> start(const std::string& command, const std::string& dir, int cols, int rows, std::function<void()> wake);
    static bool launch(const std::string& command, const std::string& dir);   // a program with a window of its own
    static std::string defaultShell();
    ~Pty();
    void write(std::string_view bytes);
    void resize(int cols, int rows);
    std::string take();      // the output since the last call
    bool ended() const;      // the shell is gone and all its output was taken
    int exitCode() const;
    struct Impl;
private:
    explicit Pty(std::shared_ptr<Impl> impl) : impl_(std::move(impl)) {}
    std::shared_ptr<Impl> impl_;
};
