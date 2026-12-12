//
// Created by Ѕaadаt Baig, 09.12.2026
//

#include "function_cgroup.h"
#include "../common/cgroup.h"

#include <cstdio>
#include <fstream>
#include <regex>
#include <utility>


namespace CAAS
{
    namespace fs = std::filesystem;

    std::optional<CgroupUsage> read_cgroup_usage(const fs::path& path)
    {
#ifdef __linux__
        if (path.empty()) return std::nullopt;
        CgroupUsage usage{path, {}};

        for (const auto* name : {"memory.current", "memory.peak", "memory.max", "memory.swap.current",
                                 "memory.swap.max", "memory.events", "memory.oom.group", "cpu.max", "cpu.stat",
                                 "pids.current", "pids.peak", "pids.max", "pids.events", "cgroup.procs", "cgroup.events"})
        {
            std::ifstream input(path / name);
            if (!input) continue;

            std::string contents;
            std::string line;

            while (std::getline(input, line))
            {
                if (!contents.empty()) contents += '\n';
                contents += line;
            }
            if (!input.bad() && input.eof()) usage.files.emplace(name, std::move(contents));
        }

        if (usage.files.empty()) return std::nullopt;
        return usage;
#else
        return std::nullopt;
#endif
    }

#ifdef __linux__
    fs::path prepareCgroupRoot()
    {
        std::ifstream input("/proc/self/cgroup");
        std::string line;

        while (std::getline(input, line))
        {
            if (!line.starts_with("0::")) continue;
            const auto current = fs::path("/sys/fs/cgroup") / fs::path(line.substr(3)).relative_path();
            if (current.filename() != "supervisor") break;
            const auto root = current.parent_path();
            writeControl(root / "cgroup.subtree_control", "+cpu +memory +pids");
            return root;
        }

        throw std::runtime_error("CAAS requires a delegated cgroup v2 service (Delegate=cpu memory pids, DelegateSubgroup=supervisor)");
    }

    FunctionCgroup::FunctionCgroup(const fs::path& root, const Function& function)
    {
        if (!std::regex_match(function.name, std::regex("[A-Za-z0-9][A-Za-z0-9_-]{0,63}"))) {
            throw std::invalid_argument("Invalid function name for cgroup");
        }

        path_ = root / ("fn-" + function.name);
        // Never reuse a previous generation while it may still contain dying tasks.
        if (!fs::create_directory(path_)) throw std::runtime_error("Previous function cgroup still exists; retry after cleanup");

        try {
            apply(function.limits);
            writeControl(path_ / "memory.oom.group", "1");
            // The group is empty here; also require write access to its kill control.
            writeControl(path_ / "cgroup.kill", "1");
        } catch (...) {
            remove();
            throw;
        }
    }

    FunctionCgroup::~FunctionCgroup()
    {
        remove();
    }

    void FunctionCgroup::apply(const ResourceLimits& limits)
    {
        if (limits.memoryMaxMb < 1 || limits.cpuMaxPercent < 1 || limits.tasksMax < 2) {
            throw std::invalid_argument("Invalid resource limits");
        }

        writeControl(path_ / "memory.max", std::to_string(static_cast<long long>(limits.memoryMaxMb) * 1024 * 1024));
        writeControl(path_ / "cpu.max", std::to_string(static_cast<long long>(limits.cpuMaxPercent) * 1000) + " 100000");
        writeControl(path_ / "pids.max", std::to_string(limits.tasksMax));
    }

    void FunctionCgroup::kill() noexcept
    {
        if (path_.empty()) return;

        try {
            writeControl(path_ / "cgroup.kill", "1");
        } catch (const std::exception& error) {
            std::fprintf(stderr, "CAAS: CRITICAL: cgroup.kill: %s\n", error.what());
        }
    }

    bool FunctionCgroup::remove() noexcept
    {
        if (path_.empty()) return true;

        // cgroupfs directories must be removed with rmdir, not remove_all.
        if (rmdir(path_.c_str()) == 0 || errno == ENOENT) {
            path_.clear();
            return true;
        }
        return false;
    }
#elif defined(__APPLE__)
    fs::path prepareCgroupRoot()
    {
        std::fprintf(stderr, "CAAS: macOS development mode; cgroup resource limits are not enforced\n");
        return {};
    }

    FunctionCgroup::FunctionCgroup(const fs::path&, const Function& function)
    {
        apply(function.limits);
    }

    FunctionCgroup::~FunctionCgroup() = default;

    void FunctionCgroup::apply(const ResourceLimits& limits)
    {
        if (limits.memoryMaxMb < 1 || limits.cpuMaxPercent < 1 || limits.tasksMax < 2) {
            throw std::invalid_argument("Invalid resource limits");
        }
    }

    void FunctionCgroup::kill() noexcept
    {
    }

    bool FunctionCgroup::remove() noexcept
    {
        return true;
    }
#else
#error Unsupported CAAS platform
#endif

}
