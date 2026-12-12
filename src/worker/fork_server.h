//
// Created by Ѕaadаt Baig, 09.12.2026
//

#pragma once

#include <filesystem>
#include <functional>
#include <chrono>
#include <sys/types.h>


namespace CAAS
{
    void armHostDeath(pid_t host);

    int serveForks(const std::filesystem::path& directory, pid_t host, const std::function<int(const std::filesystem::path&)>& execute, std::chrono::milliseconds timeout = std::chrono::seconds(5));

}
