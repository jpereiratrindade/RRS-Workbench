#include "rrsw/process.hpp"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <format>

namespace rrsw::process {
namespace {

void set_nonblocking(int fd) noexcept {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
}

void close_if_open(int& fd) noexcept {
    if (fd >= 0) {
        ::close(fd);
        fd = -1;
    }
}

}  // namespace

std::expected<ProcessResult, std::string> run_process(
    const std::filesystem::path& bin,
    const std::vector<std::string>& args,
    int timeout_ms,
    std::size_t max_output_bytes) {
    int out_pipe[2]{-1, -1};
    int err_pipe[2]{-1, -1};
    if (::pipe(out_pipe) != 0) {
        return std::unexpected(std::format("Failed to create stdout pipe: {}", std::strerror(errno)));
    }
    if (::pipe(err_pipe) != 0) {
        close_if_open(out_pipe[0]);
        close_if_open(out_pipe[1]);
        return std::unexpected(std::format("Failed to create stderr pipe: {}", std::strerror(errno)));
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        close_if_open(out_pipe[0]);
        close_if_open(out_pipe[1]);
        close_if_open(err_pipe[0]);
        close_if_open(err_pipe[1]);
        return std::unexpected(std::format("Failed to fork subprocess: {}", std::strerror(errno)));
    }

    if (pid == 0) {
        ::dup2(out_pipe[1], STDOUT_FILENO);
        ::dup2(err_pipe[1], STDERR_FILENO);
        ::close(out_pipe[0]);
        ::close(out_pipe[1]);
        ::close(err_pipe[0]);
        ::close(err_pipe[1]);

        const int devnull = ::open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDIN_FILENO);
            ::close(devnull);
        }

        std::string bin_str = bin.string();
        std::vector<std::string> args_copy = args;
        std::vector<char*> argv;
        argv.reserve(args_copy.size() + 2);
        argv.push_back(bin_str.data());
        for (auto& a : args_copy) {
            argv.push_back(a.data());
        }
        argv.push_back(nullptr);

        ::execv(bin_str.c_str(), argv.data());
        _exit(127);
    }

    close_if_open(out_pipe[1]);
    close_if_open(err_pipe[1]);
    set_nonblocking(out_pipe[0]);
    set_nonblocking(err_pipe[0]);

    ProcessResult pr;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(1, timeout_ms));
    std::array<char, 8192> buf{};

    auto drain_fd = [&](int& fd, std::string& target) {
        while (fd >= 0) {
            const ssize_t n = ::read(fd, buf.data(), buf.size());
            if (n > 0) {
                const std::size_t used = pr.stdout_text.size() + pr.stderr_text.size();
                if (used < max_output_bytes) {
                    const std::size_t room = max_output_bytes - used;
                    const std::size_t take = std::min(room, static_cast<std::size_t>(n));
                    target.append(buf.data(), take);
                    if (take < static_cast<std::size_t>(n)) {
                        pr.output_truncated = true;
                    }
                } else {
                    pr.output_truncated = true;
                }
            } else if (n == 0) {
                close_if_open(fd);
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                close_if_open(fd);
            }
        }
    };

    while (out_pipe[0] >= 0 || err_pipe[0] >= 0) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            pr.timed_out = true;
            break;
        }
        const auto remaining_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        const int poll_timeout = static_cast<int>(std::clamp<long long>(remaining_ms, 1, 250));

        pollfd pfds[2]{};
        nfds_t nfds = 0;
        if (out_pipe[0] >= 0) {
            pfds[nfds++] = pollfd{out_pipe[0], POLLIN, 0};
        }
        if (err_pipe[0] >= 0) {
            pfds[nfds++] = pollfd{err_pipe[0], POLLIN, 0};
        }

        const int ready = ::poll(pfds, nfds, poll_timeout);
        if (ready < 0) {
            if (errno == EINTR) continue;
            break;
        }

        drain_fd(out_pipe[0], pr.stdout_text);
        drain_fd(err_pipe[0], pr.stderr_text);

        if (pr.output_truncated) {
            break;
        }
    }

    if (pr.timed_out || pr.output_truncated) {
        (void)::kill(pid, SIGTERM);
        const auto term_wait = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
        int status = 0;
        bool reaped = false;
        while (std::chrono::steady_clock::now() < term_wait) {
            const pid_t r = ::waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                reaped = true;
                if (WIFEXITED(status)) pr.exit_code = WEXITSTATUS(status);
                else if (WIFSIGNALED(status)) pr.exit_code = 128 + WTERMSIG(status);
                break;
            }
            ::usleep(10000);
        }
        if (!reaped) {
            (void)::kill(pid, SIGKILL);
            while (::waitpid(pid, &status, 0) < 0) {
                if (errno != EINTR) break;
            }
            if (WIFEXITED(status)) pr.exit_code = WEXITSTATUS(status);
            else if (WIFSIGNALED(status)) pr.exit_code = 128 + WTERMSIG(status);
        }
        close_if_open(out_pipe[0]);
        close_if_open(err_pipe[0]);
        return pr;
    }

    close_if_open(out_pipe[0]);
    close_if_open(err_pipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return std::unexpected(std::format("waitpid failed: {}", std::strerror(errno)));
        }
    }
    if (WIFEXITED(status)) {
        pr.exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        pr.exit_code = 128 + WTERMSIG(status);
    }
    return pr;
}

}  // namespace rrsw::process
