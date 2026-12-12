//
// Created by Ѕaadat Baig, 09.12.2026
//

#pragma once

#include "function_registry.h"
#include "function_cgroup.h"

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>


namespace CAAS
{

    class TemporaryDirectory
    {
    public:
        TemporaryDirectory();
        ~TemporaryDirectory();
        TemporaryDirectory(const TemporaryDirectory&) = delete;
        TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
        std::filesystem::path path;
    };

    void writeFile(const std::filesystem::path& path, std::string_view content);

    enum class WorkerStatus
    {
        completed,
        failed,
        timedOut,
        notFound,
        cancelled,
        transportFailed
    };

    enum class WorkerFailurePolicy
    {
        restart,
        shutdown
    };

    struct FunctionRuntime
    {
        bool loaded = false;
        std::int64_t pid = -1;
        std::int64_t active_invocations = 0;
        std::int64_t idle_ms = 0;
        std::optional<CgroupUsage> cgroup;
    };

    class WorkerPool
    {
    public:
        WorkerPool(FunctionRegistry& registry, std::filesystem::path executable, WorkerFailurePolicy failurePolicy = WorkerFailurePolicy::restart);
        ~WorkerPool();
        WorkerPool(const WorkerPool&) = delete;
        WorkerPool& operator=(const WorkerPool&) = delete;

        WorkerStatus invoke(const std::string& name, const std::filesystem::path& directory, const std::function<bool()>& cancelled = {}, const std::function<bool()>& authorized = {});
        WorkerStatus erase(const std::string& name);
        WorkerStatus configure(const std::string& name, const FunctionConfig& config);
        WorkerStatus unload(const std::string& name);
        std::optional<FunctionRuntime> runtime_snapshot(const std::string& name);
        std::optional<CgroupUsage> server_usage() const;
        bool checkHealth();
        void requestStop() noexcept;
        bool accepting() const noexcept;

    private:
        struct State;
        std::unique_ptr<State> state_;
    };

}
