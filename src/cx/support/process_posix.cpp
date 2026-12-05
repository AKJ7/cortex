/**
 * @file process_posix.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The POSIX implementation of process.hpp: posix_spawn, pipes and waitpid.
 */
// Only on POSIX systems; process_win.cpp is the Windows counterpart. (Both files are
// compiled everywhere when cx builds itself, so each guards its own platform.)
#ifndef _WIN32

#include "cx/support/process.hpp"

#include "cx/support/error.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ranges>
#include <string_view>

#include <cstdint>
#include <mutex>

#include <fcntl.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace cx::process {
namespace {

class FileActions {
public:
    FileActions() { ::posix_spawn_file_actions_init(&actions_); }
    ~FileActions() { ::posix_spawn_file_actions_destroy(&actions_); }
    FileActions(const FileActions&) = delete;
    FileActions& operator=(const FileActions&) = delete;
    posix_spawn_file_actions_t* get() { return &actions_; }

private:
    posix_spawn_file_actions_t actions_{};
};

// macOS has no pipe2(): pipe() and then FD_CLOEXEC are two steps, and a child spawned by
// another thread in between (cx runs tools in parallel) would inherit the pipe and keep
// it open. So there, creating pipes and spawning share a lock.
#if defined(__APPLE__)
#define CX_NO_PIPE2 1
#endif

#ifdef CX_NO_PIPE2
std::mutex& spawn_mutex() {
    static std::mutex mutex;
    return mutex;
}
#endif

/// A pipe whose ends are closed in spawned children (they get dup2'd copies).
/// Without pipe2(), the caller holds spawn_mutex().
bool make_pipe(std::array<int, 2>& fds) {
#ifdef CX_NO_PIPE2
    if (::pipe(fds.data()) != 0) {
        return false;
    }
    for (int fd : fds) {
        if (::fcntl(fd, F_SETFD, FD_CLOEXEC) != 0) {
            ::close(fds[0]);
            ::close(fds[1]);
            return false;
        }
    }
    return true;
#else
    return ::pipe2(fds.data(), O_CLOEXEC) == 0;
#endif
}

/// posix_spawn_file_actions_addchdir_np: deprecated by macOS 26 in favor of POSIX 2024's
/// posix_spawn_file_actions_addchdir, which older SDKs and glibc don't declare. The _np
/// one still works everywhere cx runs.
void add_chdir(posix_spawn_file_actions_t* actions, const char* dir) {
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#endif
    ::posix_spawn_file_actions_addchdir_np(actions, dir);
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
}

int decode_status(int status) {
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return 1;
}

/// Writes `text` to the child's stdin and closes it. A child that exits without
/// reading it must not kill cx with SIGPIPE, so the signal is blocked meanwhile (after
/// the spawn, so the child doesn't inherit the mask) and a pending one is consumed.
void write_input(int fd, std::string_view text) {
    sigset_t pipe_set;
    sigset_t old_set;
    sigemptyset(&pipe_set);
    sigaddset(&pipe_set, SIGPIPE);
    ::pthread_sigmask(SIG_BLOCK, &pipe_set, &old_set);
    bool broken = false;
    while (!text.empty()) {
        const ssize_t n = ::write(fd, text.data(), text.size());
        if (n > 0) {
            text.remove_prefix(static_cast<std::size_t>(n));
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            broken = errno == EPIPE;
            break;
        }
    }
    ::close(fd);
    if (broken) {
        sigset_t pending;
        sigemptyset(&pending);
        if (::sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1) {
            int signal = 0;
            ::sigwait(&pipe_set, &signal);
        }
    }
    ::pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
}

} // namespace

std::optional<std::filesystem::path> find_program(const std::string& name) {
    if (name.find('/') != std::string::npos) {
        if (::access(name.c_str(), X_OK) == 0) {
            return std::filesystem::path{name};
        }
        return std::nullopt;
    }
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return std::nullopt;
    }
    for (auto part : std::string_view{path_env} | std::views::split(':')) {
        std::string_view dir{part.begin(), part.end()};
        if (dir.empty()) {
            dir = ".";
        }
        auto candidate = std::filesystem::path{dir} / name;
        if (::access(candidate.c_str(), X_OK) == 0 && !fs::is_directory(candidate)) {
            return candidate;
        }
    }
    return std::nullopt;
}

Result<std::filesystem::path> current_executable() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    ::_NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (::_NSGetExecutablePath(buffer.data(), &size) != 0) {
        return fail("could not find the path of the running cx");
    }
    buffer.resize(std::strlen(buffer.c_str()));
    return fs::weakly_canonical(buffer);
#else
    // Linux; the BSDs with procfs mounted (FreeBSD: /proc/curproc/file).
    for (const char* link : {"/proc/self/exe", "/proc/curproc/file"}) {
        std::error_code ec;
        auto target = std::filesystem::read_symlink(link, ec);
        if (!ec) {
            return fs::weakly_canonical(target);
        }
    }
    return fail("could not find the path of the running cx (is /proc mounted?)");
#endif
}

Result<Output> run(const std::vector<std::string>& argv, const Options& options) {
    if (argv.empty()) {
        return fail("internal error: empty command line");
    }
    if (term::verbose()) {
        term::status("Running", "`{}`", to_display(argv));
    }

    std::vector<char*> c_argv;
    c_argv.reserve(argv.size() + 1);
    for (const auto& arg : argv) {
        c_argv.push_back(const_cast<char*>(arg.c_str()));
    }
    c_argv.push_back(nullptr);

#ifdef CX_NO_PIPE2
    // Until the child is spawned: see make_pipe().
    std::unique_lock spawn_lock{spawn_mutex()};
#endif
    FileActions actions;
    std::array<int, 2> out_pipe{-1, -1};
    const bool streaming = static_cast<bool>(options.on_output);
    const bool capture = options.capture_stdout || streaming;
    if (capture) {
        if (!make_pipe(out_pipe)) {
            return fail("failed to create pipe: {}", std::strerror(errno));
        }
        ::posix_spawn_file_actions_adddup2(actions.get(), out_pipe[1], STDOUT_FILENO);
        if (streaming) {
            ::posix_spawn_file_actions_adddup2(actions.get(), out_pipe[1], STDERR_FILENO);
        }
    }
    if (options.stdout_to_stderr && !capture) {
        ::posix_spawn_file_actions_adddup2(actions.get(), STDERR_FILENO, STDOUT_FILENO);
    }
    if (options.silence_stderr) {
        ::posix_spawn_file_actions_addopen(actions.get(), STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    }
    if (options.cwd) {
        add_chdir(actions.get(), options.cwd->c_str());
    }
    std::array<int, 2> in_pipe{-1, -1};
    if (options.input) {
        if (!make_pipe(in_pipe)) {
            if (capture) {
                ::close(out_pipe[0]);
                ::close(out_pipe[1]);
            }
            return fail("failed to create pipe: {}", std::strerror(errno));
        }
        ::posix_spawn_file_actions_adddup2(actions.get(), in_pipe[0], STDIN_FILENO);
    }

    pid_t pid = 0;
    const int rc = ::posix_spawnp(&pid, c_argv[0], actions.get(), nullptr, c_argv.data(), environ);
#ifdef CX_NO_PIPE2
    spawn_lock.unlock();
#endif
    if (capture) {
        ::close(out_pipe[1]);
    }
    if (options.input) {
        ::close(in_pipe[0]);
    }
    if (rc != 0) {
        if (capture) {
            ::close(out_pipe[0]);
        }
        if (options.input) {
            ::close(in_pipe[1]);
        }
        return fail("failed to run `{}`: {}", argv[0], std::strerror(rc));
    }
    if (options.input) {
        write_input(in_pipe[1], *options.input);
    }

    Output result;
    if (capture) {
        std::array<char, 4096> buffer{};
        for (;;) {
            const ssize_t n = ::read(out_pipe[0], buffer.data(), buffer.size());
            if (n > 0) {
                const std::string_view chunk{buffer.data(), static_cast<std::size_t>(n)};
                if (streaming) {
                    options.on_output(chunk);
                } else {
                    result.stdout_text.append(chunk);
                }
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
        ::close(out_pipe[0]);
    }

    // Ignored only after the spawn: a child inherits ignored signals.
    struct sigaction previous{};
    if (options.forward_interrupt) {
        struct sigaction ignore{};
        ignore.sa_handler = SIG_IGN;
        sigemptyset(&ignore.sa_mask);
        ::sigaction(SIGINT, &ignore, &previous);
    }
    int status = 0;
    int waited = 0;
    while ((waited = ::waitpid(pid, &status, 0)) < 0 && errno == EINTR) {
    }
    const int wait_errno = errno;
    if (options.forward_interrupt) {
        ::sigaction(SIGINT, &previous, nullptr);
    }
    if (waited < 0) {
        return fail("failed to wait for `{}`: {}", argv[0], std::strerror(wait_errno));
    }
    result.exit_code = decode_status(status);
    return result;
}

} // namespace cx::process

#endif
