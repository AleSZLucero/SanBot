#include "core/process.hpp"

#include <array>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace sanbot::core {

namespace {

class UniqueFd {
public:
    UniqueFd() noexcept = default;
    explicit UniqueFd(int fd) noexcept : fd_(fd) {}
    ~UniqueFd() noexcept { reset(); }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;

    UniqueFd(UniqueFd&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
    UniqueFd& operator=(UniqueFd&& other) noexcept {
        if (this != &other) {
            reset();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }

    [[nodiscard]] int get() const noexcept { return fd_; }
    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0; }

    void reset(int new_fd = -1) noexcept {
        if (fd_ >= 0) {
            ::close(fd_);
        }
        fd_ = new_fd;
    }

private:
    int fd_{-1};
};

bool set_nonblocking_cloexec(int fd) noexcept {
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return false;
    }
    int fd_flags = ::fcntl(fd, F_GETFD, 0);
    if (fd_flags < 0 || ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) < 0) {
        return false;
    }
    return true;
}

void drain_fd(int fd, std::string& out, std::size_t max_bytes, bool& eof) noexcept {
    std::array<char, 8192> buf{};
    while (true) {
        ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n > 0) {
            if (out.size() < max_bytes) {
                std::size_t allowed = max_bytes - out.size();
                std::size_t to_copy = static_cast<std::size_t>(n) < allowed
                                          ? static_cast<std::size_t>(n)
                                          : allowed;
                out.append(buf.data(), to_copy);
            }
        } else if (n == 0) {
            eof = true;
            break;
        } else {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            eof = true;
            break;
        }
    }
}

} 

ProcessResult run_process(const std::vector<std::string>& argv,
                          const ProcessOptions& opts) noexcept {
    ProcessResult res{};
    if (argv.empty()) {
        res.spawn_failed = true;
        return res;
    }

    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) < 0) {
        res.spawn_failed = true;
        return res;
    }
    if (::pipe(err_pipe) < 0) {
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        res.spawn_failed = true;
        return res;
    }

    UniqueFd out_read(out_pipe[0]);
    UniqueFd out_write(out_pipe[1]);
    UniqueFd err_read(err_pipe[0]);
    UniqueFd err_write(err_pipe[1]);

    if (!set_nonblocking_cloexec(out_read.get()) ||
        !set_nonblocking_cloexec(err_read.get())) {
        res.spawn_failed = true;
        return res;
    }

    posix_spawn_file_actions_t actions{};
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out_write.get(), STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&actions, err_write.get(), STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, out_write.get());
    posix_spawn_file_actions_addclose(&actions, err_write.get());
    if (!opts.working_dir.empty()) {
        posix_spawn_file_actions_addchdir_np(&actions, opts.working_dir.c_str());
    }

    posix_spawnattr_t attr{};
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);

    std::vector<char*> c_argv;
    c_argv.reserve(argv.size() + 1);
    for (const auto& arg : argv) {
        c_argv.push_back(const_cast<char*>(arg.c_str()));
    }
    c_argv.push_back(nullptr);

    std::vector<std::string> env_storage;
    std::vector<char*> c_env;
    char** spawn_env = environ;

    if (!opts.extra_env.empty()) {
        for (char** e = environ; *e != nullptr; ++e) {
            env_storage.emplace_back(*e);
        }
        for (const auto& kv : opts.extra_env) {
            env_storage.push_back(kv);
        }
        c_env.reserve(env_storage.size() + 1);
        for (auto& s : env_storage) {
            c_env.push_back(s.data());
        }
        c_env.push_back(nullptr);
        spawn_env = c_env.data();
    }

    const auto start = std::chrono::steady_clock::now();
    pid_t pid = -1;
    int rc = ::posix_spawnp(&pid, c_argv[0], &actions, &attr, c_argv.data(), spawn_env);

    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);

    out_write.reset();
    err_write.reset();

    if (rc != 0) {
        res.spawn_failed = true;
        res.stderr_data = std::strerror(rc);
        return res;
    }

    bool out_eof = false;
    bool err_eof = false;

    while (!out_eof || !err_eof) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start);
        const auto max_ms = std::chrono::duration_cast<std::chrono::milliseconds>(opts.timeout);

        if (elapsed >= max_ms) {
            res.timed_out = true;
            ::kill(-pid, SIGTERM);
            ::usleep(200'000); 
            ::kill(-pid, SIGKILL);
            break;
        }

        const int remaining_ms = static_cast<int>((max_ms - elapsed).count());
        std::array<pollfd, 2> pfds{{
            {out_eof ? -1 : out_read.get(), POLLIN, 0},
            {err_eof ? -1 : err_read.get(), POLLIN, 0},
        }};

        int poll_rc = ::poll(pfds.data(), pfds.size(), remaining_ms);
        if (poll_rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (poll_rc == 0) continue;

        if (!out_eof && (pfds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            drain_fd(out_read.get(), res.stdout_data, opts.max_output_bytes, out_eof);
        }
        if (!err_eof && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            drain_fd(err_read.get(), res.stderr_data, opts.max_output_bytes, err_eof);
        }
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) break;
    }

    res.duration = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start);

    if (WIFEXITED(status)) {
        res.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        res.exit_code = 128 + WTERMSIG(status);
    }

    return res;
}

} // namespace sanbot::core
