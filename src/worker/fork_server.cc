//
// Created by Ѕaadat Baig, 09.12.2026
//

#include "fork_server.h"
#include "../common/ipc.h"

#include <csignal>
#include <cstdio>
#include <poll.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#include <vector>
#include <algorithm>
#include <cstdint>


namespace CAAS
{
    namespace {

        using ЅteadyClock = std::chrono::steady_clock;
        struct Child
        {
            pid_t pid;
            int client;
            ЅteadyClock::time_point deadline;
            char terminationReply = 0;
        };

        void respond(int client, char status)
        {
            IPC::sendAll(client, std::string_view(&status, 1));
            close(client);
        }

        void emergencyExit()
        {
            // The host creates a dedicated process group for each fork server.
            if (getpgrp() == getpid()) kill(-getpid(), SIGKILL);
            _exit(1);
        }

        void terminate(Child& child, char reply)
        {
            kill(child.pid, SIGKILL);
            child.terminationReply = reply;
            child.deadline = ЅteadyClock::now() + std::chrono::seconds(10);
        }

        void reap(std::vector<Child>& children)
        {
            // oh sweet child, for your death is inevitable...
            for (auto it = children.begin(); it != children.end();)
            {
                char unexpected;
                const auto received = recv(it->client, &unexpected, 1, MSG_DONTWAIT);
                const bool abandoned = received >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR);
                if (abandoned && !it->terminationReply) {
                    terminate(*it, IPC::cancelled);
                }

                int status = 0;
                const auto result = waitpid(it->pid, &status, WNOHANG);
                if (result < 0 && errno == EINTR) {
                    continue;
                }

                if (result == 0) {
                    if (ЅteadyClock::now() >= it->deadline) {
                        if (it->terminationReply) {
                            std::fprintf(stderr, "CAAS: CRITICAL: invocation %ld not reaped after SIGKILL; retrying\n", static_cast<long>(it->pid));
                            terminate(*it, it->terminationReply);
                        } else {
                            terminate(*it, IPC::timedOut);
                        }
                    }

                    ++it;
                    continue;
                }

                char reply = IPC::failed;
                if (result == it->pid) {
                    if (it->terminationReply) reply = it->terminationReply;
                    else if (WIFEXITED(status) && WEXITSTATUS(status) == 0) reply = IPC::completed;
                }

                respond(it->client, reply);
                it = children.erase(it);
            }
        }

        std::string receivePath(int fd)
        {
            const auto deadline = ЅteadyClock::now() + std::chrono::milliseconds(250);
            std::string path;
            char buffer[256];

            while (path.size() < 1024 && ЅteadyClock::now() < deadline)
            {
                const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - ЅteadyClock::now());
                pollfd event{fd, POLLIN, 0};

                const int ready = poll(&event, 1, static_cast<int>(std::max<std::int64_t>(0, left.count())));
                if (ready < 0 && errno == EINTR) continue;
                if (ready <= 0) break;

                const auto count = recv(fd, buffer, sizeof(buffer), 0);
                if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
                if (count <= 0) break;

                path.append(buffer, static_cast<std::size_t>(count));
                const auto end = path.find('\n');
                if (end != std::string::npos) {
                    if (end + 1 != path.size() || end == 0 || end >= 1024) return {};
                    path.resize(end);

                    return path;
                }
            }

            return {};
        }

    }

    void armHostDeath(pid_t host)
    {
#ifdef __linux__
        if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0L, 0L, 0L) < 0) emergencyExit();
#endif
        if (host <= 0 || getppid() != host) emergencyExit();
    }

    int serveForks(const std::filesystem::path& directory, pid_t host, const std::function<int(const std::filesystem::path&)>& execute, std::chrono::milliseconds timeout)
    {
        const auto address = IPC::address(directory / "worker.sock");
        const int listener = socket(AF_UNIX, SOCK_STREAM, 0);
        if (listener < 0) {
            return 1;
        }

        if (!IPC::configure(listener) || !IPC::nonblocking(listener) || bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0 || listen(listener, 16) < 0) {
            close(listener);
            return 1;
        }

        std::vector<Child> children;
        for (;;)
        {
            if (getppid() != host) emergencyExit();

            reap(children);

            pollfd event{listener, POLLIN, 0};
#ifdef __linux__
            // armHostDeath() has already installed PDEATHSIG; idle workers need no timer.
            const int pollTimeout = children.empty() ? -1 : 5;
#else
            // Keep polling getppid() on macOS, where PDEATHSIG is unavailable
            const int pollTimeout = children.empty() ? 100 : 5;
#endif

            const int ready = poll(&event, 1, pollTimeout);
            if (ready < 0 && errno == EINTR) {
                continue;
            }
            if (ready < 0) {
                break;
            }
            if (ready == 0) {
                continue;
            }

            const int client = accept(listener, nullptr, nullptr);
            if (client < 0) {
                continue;
            }

            if (!IPC::configure(client) || !IPC::nonblocking(client)) {
                close(client);
                continue;
            }

            const auto path = receivePath(client);
            if (path == "PING") {
                respond(client, IPC::pong);
                continue;
            }
            if (path.empty()) {
                respond(client, IPC::failed);
                continue;
            }

            char unexpected;
            const auto received = recv(client, &unexpected, 1, MSG_DONTWAIT);
            if (received >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                respond(client, IPC::cancelled);
                continue;
            }

#ifdef __linux__
            const pid_t parent = getpid();
#endif
            const pid_t pid = fork();
            if (pid == 0) {
#ifdef __linux__
                // Arm before running module code; also cover death before prctl().
                if (prctl(PR_SET_PDEATHSIG, SIGKILL, 0L, 0L, 0L) < 0 || getppid() != parent) {
                    _exit(1);
                }
#endif
                close(listener);
                close(client);
                for (const auto& child : children)
                {
                    close(child.client);
                }

                _exit(execute(path));
            }

            if (pid < 0) {
                respond(client, IPC::failed);
                continue;
            }

            children.push_back({pid, client, ЅteadyClock::now() + timeout});
        }

        emergencyExit();
        return 1;
    }

}
