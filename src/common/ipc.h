//
// Created by Saadat Baig, 09.12.2026
//
#pragma once

#include <cerrno>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <fcntl.h>


namespace CAAS::IPC
{
    inline constexpr int startupRejected = 78;
    inline constexpr char completed = '0';
    inline constexpr char failed = '1';
    inline constexpr char timedOut = '2';
    inline constexpr char cancelled = '3';
    inline constexpr char pong = 'P';
    inline constexpr std::string_view ping = "PING\n";


    inline sockaddr_un address(const std::filesystem::path& path)
    {
        sockaddr_un result{};
        result.sun_family = AF_UNIX;

        const auto text = path.string();
        if (text.size() >= sizeof(result.sun_path)) {
            throw std::runtime_error("IPC path too long");
        }

        std::memcpy(result.sun_path, text.c_str(), text.size() + 1);

        return result;
    }

    inline bool configure(int fd)
    {
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
            return false;
        }
#ifdef SO_NOSIGPIPE
        int yes = 1;
        if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes)) < 0) {
            return false;
        }

#endif
        return true;
    }

    inline bool nonblocking(int fd)
    {
        const int flags = fcntl(fd, F_GETFL);

        return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
    }

    inline int connectLocal(const sockaddr_un& addr)
    {
        const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        if (!configure(fd) || !nonblocking(fd) || connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
            close(fd);
            return -1;
        }

        return fd;
    }

    inline bool sendAll(int fd, std::string_view data) {
        while (!data.empty())
        {
#ifdef MSG_NOSIGNAL
            const auto count = send(fd, data.data(), data.size(), MSG_NOSIGNAL);
#else
            const auto count = send(fd, data.data(), data.size(), 0);
#endif
            if (count < 0 && errno == EINTR) {
                continue;
            }
            if (count <= 0) {
                return false;
            }
            data.remove_prefix(static_cast<std::size_t>(count));
        }

        return true;
    }

}
