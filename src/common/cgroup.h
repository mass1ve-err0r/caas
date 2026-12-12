//
// Created by Saadat Baig, 09.12.2026
//
#pragma once

#include <cerrno>
#include <filesystem>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>


namespace CAAS
{
#ifdef __linux__
    inline void writeControl(const std::filesystem::path& path, std::string_view value)
    {
        const int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) throw std::system_error(errno, std::generic_category(), path.string());
        ssize_t written;
        do {
            written = write(fd, value.data(), value.size());
        } while (written < 0 && errno == EINTR);
        const int error = errno;
        close(fd);
        if (written != static_cast<ssize_t>(value.size())) {
            throw std::system_error(written < 0 ? error : EIO, std::generic_category(), path.string());
        }
    }

    inline void joinCgroup(const std::filesystem::path& path)
    {
        writeControl(path / "cgroup.procs", std::to_string(getpid()));
    }
#elif defined(__APPLE__)
    // cgroups shim
    inline void joinCgroup(const std::filesystem::path&) {}
#else
#error Unsupported CAAS platform
#endif

}
