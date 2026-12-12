//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "function_registry.h"
#include <map>


namespace CAAS
{

    std::filesystem::path prepareCgroupRoot();

    struct CgroupUsage
    {
        std::filesystem::path path;
        std::map<std::string, std::string> files;
    };

    std::optional<CgroupUsage> read_cgroup_usage(const std::filesystem::path& path);

    class FunctionCgroup
    {
    public:
        FunctionCgroup(const std::filesystem::path& root, const Function& function);
        ~FunctionCgroup();
        FunctionCgroup(const FunctionCgroup&) = delete;
        FunctionCgroup& operator=(const FunctionCgroup&) = delete;

        void apply(const ResourceLimits& limits);
        void kill() noexcept;
        bool remove() noexcept;
        const std::filesystem::path& path() const
        {
            return path_;
        }

    private:
        std::filesystem::path path_;
    };

}
