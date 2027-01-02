/**
 * @file process_win.cpp
 *
 * @copyright Copyright (C) 2026 AKJ7. Licensed under the Apache License 2.0.
 *
 * @brief The Windows implementation of process.hpp.
 *
 * CreateProcessW with a quoted command line, anonymous pipes, and
 * WaitForSingleObject. Strings are UTF-8 inside cx and converted to UTF-16 only
 * here, at the OS boundary.
 */
// Only on Windows; process_posix.cpp is the POSIX counterpart. (Both files are
// compiled everywhere when cx builds itself, so each guards its own platform.)
#ifdef _WIN32

#include "cx/support/process.hpp"

#include "cx/support/error.hpp"
#include "cx/support/fs.hpp"
#include "cx/support/term.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cwctype>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace cx::process {
namespace {

std::wstring widen(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int size = ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
    return out;
}

std::string last_error_message() {
    const DWORD code = ::GetLastError();
    char* buffer = nullptr;
    const DWORD length = ::FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0,
        reinterpret_cast<char*>(&buffer), 0, nullptr);
    std::string out = length > 0 ? std::string{buffer, length} : std::format("error {}", code);
    ::LocalFree(buffer);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == '.')) {
        out.pop_back();
    }
    return out;
}

/// Closes a handle when it goes out of scope.
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h) {}
    ~Handle() { reset(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : h_(std::exchange(other.h_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        if (this != &other) {
            reset();
            h_ = std::exchange(other.h_, nullptr);
        }
        return *this;
    }
    [[nodiscard]] HANDLE get() const { return h_; }
    void reset() {
        if (h_ != nullptr && h_ != INVALID_HANDLE_VALUE) {
            ::CloseHandle(h_);
        }
        h_ = nullptr;
    }

private:
    HANDLE h_ = nullptr;
};

/// An inheritable copy of `source` for the child.
Result<Handle> inheritable(HANDLE source) {
    HANDLE copy = nullptr;
    if (source == nullptr || source == INVALID_HANDLE_VALUE) {
        return Handle{};
    }
    if (::DuplicateHandle(::GetCurrentProcess(), source, ::GetCurrentProcess(), &copy, 0, TRUE,
                          DUPLICATE_SAME_ACCESS) == 0) {
        return fail("could not prepare a handle for a child process: {}", last_error_message());
    }
    return Handle{copy};
}

/// PATHEXT, lower-cased: the extensions Windows runs without being told.
std::vector<std::string> executable_extensions() {
    std::string text = ".COM;.EXE;.BAT;.CMD";
    if (const char* env = std::getenv("PATHEXT"); env != nullptr && *env != '\0') {
        text = env;
    }
    std::vector<std::string> out;
    for (auto part : text | std::views::split(';')) {
        std::string ext{part.begin(), part.end()};
        for (auto& c : ext) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        if (!ext.empty()) {
            out.push_back(std::move(ext));
        }
    }
    return out;
}

std::optional<std::filesystem::path> with_extensions(const std::filesystem::path& candidate) {
    if (candidate.has_extension()) {
        return fs::is_regular_file(candidate) ? std::optional{candidate} : std::nullopt;
    }
    for (const auto& ext : executable_extensions()) {
        auto with_ext = candidate;
        with_ext += ext;
        if (fs::is_regular_file(with_ext)) {
            return with_ext;
        }
    }
    return std::nullopt;
}

struct EnvironmentDeleter {
    void operator()(wchar_t* block) const { ::FreeEnvironmentStringsW(block); }
};

/// Windows variable names don't care about case.
bool same_name(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           std::ranges::equal(a, b, [](wchar_t x, wchar_t y) { return ::towupper(x) == ::towupper(y); });
}

/// cx's environment block with `overrides` applied (only `overrides` with `clear`), for
/// CREATE_UNICODE_ENVIRONMENT.
std::wstring child_environment(const std::vector<std::pair<std::string, std::string>>& overrides, bool clear) {
    std::vector<std::pair<std::wstring, std::wstring>> wide;
    for (const auto& [name, value] : overrides) {
        wide.emplace_back(widen(name), widen(value));
    }
    std::wstring block;
    const std::unique_ptr<wchar_t, EnvironmentDeleter> current{::GetEnvironmentStringsW()};
    if (current && !clear) {
        // "NAME=value\0NAME=value\0\0"; entries starting with '=' are the per-drive directories.
        for (const wchar_t* entry = current.get(); *entry != L'\0';) {
            const std::wstring_view item{entry};
            const auto name = item.substr(0, item.find(L'=', 1));
            if (std::ranges::none_of(wide, [&](const auto& o) { return same_name(o.first, name); })) {
                block.append(item);
                block.push_back(L'\0');
            }
            entry += item.size() + 1;
        }
    }
    for (const auto& [name, value] : wide) {
        block += name + L"=" + value;
        block.push_back(L'\0');
    }
    if (block.empty()) {
        block.push_back(L'\0'); // an empty block is still two NULs
    }
    block.push_back(L'\0');
    return block;
}

} // namespace

std::optional<std::filesystem::path> find_program_in(const std::string& name,
                                                     const std::vector<std::filesystem::path>& dirs) {
    for (const auto& dir : dirs) {
        if (auto found = with_extensions(dir / name)) {
            return found;
        }
    }
    return std::nullopt;
}

Result<void> set_environment(const std::string& name, const std::string& value) {
    // The C runtime's setter: getenv() and the children's environment block both see it.
    if (::_putenv_s(name.c_str(), value.c_str()) != 0) {
        return fail("could not set the environment variable `{}`", name);
    }
    return {};
}

std::optional<std::filesystem::path> find_program(const std::string& name) {
    if (name.find_first_of("/\\") != std::string::npos) {
        return with_extensions(std::filesystem::path{name});
    }
    const char* path_env = std::getenv("PATH");
    if (path_env == nullptr) {
        return std::nullopt;
    }
    for (auto part : std::string_view{path_env} | std::views::split(';')) {
        std::string_view dir{part.begin(), part.end()};
        if (dir.empty()) {
            continue;
        }
        if (auto found = with_extensions(std::filesystem::path{std::string{dir}} / name)) {
            return found;
        }
    }
    return std::nullopt;
}

std::optional<std::pair<unsigned, unsigned>> user_and_group() { return std::nullopt; }

Result<std::filesystem::path> current_executable() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = ::GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return fail("could not find the path of the running cx: {}", last_error_message());
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return fs::weakly_canonical(std::filesystem::path{buffer});
        }
        buffer.resize(buffer.size() * 2); // truncated: try a larger buffer
    }
}

Result<Output> run(const std::vector<std::string>& argv, const Options& options) {
    if (argv.empty()) {
        return fail("internal error: empty command line");
    }
    if (term::verbose()) {
        term::status("Running", "`{}`", to_display(argv));
    }
    const auto program = find_program(argv[0]);
    if (!program) {
        return fail("failed to run `{}`: it was not found in PATH", argv[0]);
    }
    // Batch files can only run through cmd.exe, and cx never goes through a shell.
    const auto ext = program->extension().string();
    if (ext == ".bat" || ext == ".cmd" || ext == ".BAT" || ext == ".CMD") {
        return fail("failed to run `{}`: `{}` is a batch file, and cx only runs programs", argv[0],
                    program->string());
    }

    Handle out_read;
    Handle out_write;
    const bool streaming = static_cast<bool>(options.on_output);
    const bool capture = options.capture_stdout || streaming;
    if (capture) {
        SECURITY_ATTRIBUTES sa{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr,
                               .bInheritHandle = TRUE};
        HANDLE r = nullptr;
        HANDLE w = nullptr;
        if (::CreatePipe(&r, &w, &sa, 0) == 0) {
            return fail("failed to create a pipe: {}", last_error_message());
        }
        out_read = Handle{r};
        out_write = Handle{w};
        // Only the child's end may be inherited.
        ::SetHandleInformation(out_read.get(), HANDLE_FLAG_INHERIT, 0);
    }
    Handle in_read;
    Handle in_write;
    if (options.input) {
        SECURITY_ATTRIBUTES sa{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr,
                               .bInheritHandle = TRUE};
        HANDLE r = nullptr;
        HANDLE w = nullptr;
        if (::CreatePipe(&r, &w, &sa, 0) == 0) {
            return fail("failed to create a pipe: {}", last_error_message());
        }
        in_read = Handle{r};
        in_write = Handle{w};
        ::SetHandleInformation(in_write.get(), HANDLE_FLAG_INHERIT, 0);
    }
    auto child_in = options.input ? Result<Handle>{Handle{}} : inheritable(::GetStdHandle(STD_INPUT_HANDLE));
    auto child_out = capture ? Result<Handle>{Handle{}}
                     : options.stdout_to_stderr ? inheritable(::GetStdHandle(STD_ERROR_HANDLE))
                                                : inheritable(::GetStdHandle(STD_OUTPUT_HANDLE));
    Result<Handle> child_err = Handle{};
    if (options.silence_stderr) {
        SECURITY_ATTRIBUTES sa{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = nullptr,
                               .bInheritHandle = TRUE};
        child_err = Handle{::CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr)};
    } else {
        child_err = inheritable(::GetStdHandle(STD_ERROR_HANDLE));
    }
    if (!child_in || !child_out || !child_err) {
        return fail("failed to run `{}`: could not set up its standard streams", argv[0]);
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = options.input ? in_read.get() : child_in->get();
    startup.hStdOutput = capture ? out_write.get() : child_out->get();
    startup.hStdError = streaming ? out_write.get() : child_err->get();

    auto command_line = widen(windows_command_line(argv));
    const auto application = program->wstring();
    const auto cwd = options.cwd ? options.cwd->wstring() : std::wstring{};
    // Children inherit the error mode. Without this, a program that can't find a DLL (or that
    // crashes) waits on a dialog box, which hangs forever where nobody can click it, as in CI.
    static const bool quiet_errors = [] {
        ::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
        return true;
    }();
    (void)quiet_errors;
    const bool own_env = !options.env.empty() || options.clear_env;
    auto environment = own_env ? child_environment(options.env, options.clear_env) : std::wstring{};
    PROCESS_INFORMATION info{};
    const BOOL started = ::CreateProcessW(
        application.c_str(), command_line.data(), nullptr, nullptr, TRUE, own_env ? CREATE_UNICODE_ENVIRONMENT : 0,
        own_env ? environment.data() : nullptr, options.cwd ? cwd.c_str() : nullptr, &startup, &info);
    out_write.reset(); // the child has its copy; EOF arrives when it exits
    if (started == 0) {
        return fail("failed to run `{}`: {}", argv[0], last_error_message());
    }
    Handle process{info.hProcess};
    Handle thread{info.hThread};
    if (options.input) {
        // Small inputs fit in the pipe's buffer, so this doesn't wait for the child to read.
        in_read.reset();
        std::string_view text = *options.input;
        DWORD written = 0;
        while (!text.empty() &&
               ::WriteFile(in_write.get(), text.data(), static_cast<DWORD>(text.size()), &written, nullptr) != 0 &&
               written > 0) {
            text.remove_prefix(written);
        }
        in_write.reset();
    }

    Output result;
    if (capture) {
        std::array<char, 4096> buffer{};
        DWORD n = 0;
        while (::ReadFile(out_read.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr) != 0 &&
               n > 0) {
            const std::string_view chunk{buffer.data(), n};
            if (streaming) {
                options.on_output(chunk);
            } else {
                result.stdout_text.append(chunk);
            }
        }
    }
    // The child gets Ctrl-C from the console too; cx outlives it to report its exit code.
    if (options.forward_interrupt) {
        ::SetConsoleCtrlHandler(nullptr, TRUE);
    }
    ::WaitForSingleObject(process.get(), INFINITE);
    if (options.forward_interrupt) {
        ::SetConsoleCtrlHandler(nullptr, FALSE);
    }
    DWORD code = 1;
    ::GetExitCodeProcess(process.get(), &code);
    result.exit_code = static_cast<int>(code);
    return result;
}

// --- Child --------------------------------------------------------

struct Child::State {
    Handle process;
    Handle job; // everything the child starts is in it, so terminate() stops that too
    std::optional<int> exit_code;
};

Child::Child(std::unique_ptr<State> state) : state_(std::move(state)) {}
Child::Child(Child&& other) noexcept = default;
Child& Child::operator=(Child&& other) noexcept {
    if (this != &other) {
        if (state_ && !state_->exit_code) {
            (void)terminate();
        }
        state_ = std::move(other.state_);
    }
    return *this;
}
Child::~Child() {
    if (state_ && !state_->exit_code) {
        (void)terminate();
    }
}

Result<Child> Child::spawn(const std::vector<std::string>& argv) {
    if (argv.empty()) {
        return fail("internal error: empty command line");
    }
    if (term::verbose()) {
        term::status("Running", "`{}`", to_display(argv));
    }
    const auto program = find_program(argv[0]);
    if (!program) {
        return fail("failed to run `{}`: it was not found in PATH", argv[0]);
    }
    Handle job{::CreateJobObjectW(nullptr, nullptr)};
    if (job.get() == nullptr) {
        return fail("failed to run `{}`: {}", argv[0], last_error_message());
    }
    // Closing the job (when cx ends) stops whatever is left in it.
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    auto command_line = widen(windows_command_line(argv));
    const auto application = program->wstring();
    PROCESS_INFORMATION info{};
    // Suspended until it is in the job, so nothing it starts escapes.
    if (::CreateProcessW(application.c_str(), command_line.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr,
                         nullptr, &startup, &info) == 0) {
        return fail("failed to run `{}`: {}", argv[0], last_error_message());
    }
    Handle process{info.hProcess};
    Handle thread{info.hThread};
    ::AssignProcessToJobObject(job.get(), process.get());
    ::ResumeThread(thread.get());
    auto state = std::make_unique<State>();
    state->process = std::move(process);
    state->job = std::move(job);
    return Child{std::move(state)};
}

std::optional<int> Child::poll() {
    if (!state_) {
        return 1;
    }
    if (!state_->exit_code && ::WaitForSingleObject(state_->process.get(), 0) == WAIT_OBJECT_0) {
        DWORD code = 1;
        ::GetExitCodeProcess(state_->process.get(), &code);
        state_->exit_code = static_cast<int>(code);
        ::TerminateJobObject(state_->job.get(), 1); // what it left running
    }
    return state_->exit_code;
}

int Child::terminate(std::chrono::milliseconds) {
    if (!state_) {
        return 1;
    }
    if (const auto code = poll()) {
        return *code;
    }
    ::TerminateJobObject(state_->job.get(), 1);
    ::WaitForSingleObject(state_->process.get(), INFINITE);
    DWORD code = 1;
    ::GetExitCodeProcess(state_->process.get(), &code);
    state_->exit_code = static_cast<int>(code);
    return *state_->exit_code;
}

namespace {

volatile LONG g_interrupted = 0;

BOOL WINAPI on_interrupt(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT || type == CTRL_CLOSE_EVENT) {
        ::InterlockedExchange(&g_interrupted, 1);
        return TRUE;
    }
    return FALSE;
}

} // namespace

void catch_interrupts() { ::SetConsoleCtrlHandler(on_interrupt, TRUE); }

bool interrupted() { return ::InterlockedCompareExchange(&g_interrupted, 0, 0) != 0; }

} // namespace cx::process

#endif
