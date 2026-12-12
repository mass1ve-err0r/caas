//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>


struct sqlite3;

namespace CAAS
{
    struct ResourceLimits
    {
        int memoryMaxMb = 128;
        int cpuMaxPercent = 200;
        int tasksMax = 17;
    };

    struct FunctionConfig
    {
        int ttl = -1;
        ResourceLimits limits;
    };

    struct Function
    {
        std::string name;
        std::string extension;
        std::string manifest;
        std::string binary;
        int ttl = -1;
        ResourceLimits limits;
    };

    struct User
    {
        std::int64_t id;
        std::string username;
        std::string passwordHash;
        bool admin;
    };

    struct FunctionAccess
    {
        bool authEnabled = false;
        std::vector<std::int64_t> userIds;
    };

    struct InvocationAccess
    {
        bool authEnabled;
        bool credentialsValid;
        bool assigned;
        std::string maintenance_message;
    };

    struct FunctionMetadata
    {
        std::string name;
        std::string extension;
        std::string manifest;
        std::int64_t binary_bytes;
        FunctionConfig config;
        bool auth_enabled;
        std::string maintenance_message;
    };

    struct ServerSettings
    {
        int httpThreads;
        int executionThreads;
    };

    class FunctionRegistry
    {
    public:
        explicit FunctionRegistry(const std::filesystem::path& database);
        ~FunctionRegistry();
        FunctionRegistry(const FunctionRegistry&) = delete;
        FunctionRegistry& operator=(const FunctionRegistry&) = delete;

        ServerSettings settings();
        void update_settings(const ServerSettings& settings);
        std::vector<FunctionMetadata> metadata(const std::optional<std::string>& name = std::nullopt);
        bool set_maintenance(const std::string& name, const std::string& message);
        bool insert(const Function& function, const FunctionAccess& access = {});
        bool exists(const std::string& name);
        bool erase(const std::string& name);
        std::optional<FunctionConfig> config(const std::string& name);
        bool updateConfig(const std::string& name, const FunctionConfig& config);
        std::optional<Function> find(const std::string& name);

        std::optional<User> user(const std::string& username);
        std::optional<User> user(std::int64_t id);
        std::vector<User> users();
        bool createUser(const std::string& username, const std::string& hash, bool admin);
        bool deleteUser(std::int64_t id);
        bool changePassword(std::int64_t id, const std::string& hash);
        std::optional<FunctionAccess> access(const std::string& name);
        bool updateAccess(const std::string& name, const FunctionAccess& access);
        std::optional<InvocationAccess> invocationAccess(const std::string& name, const std::optional<User>& user);

    private:
        sqlite3* database_ = nullptr;
        std::mutex mutex_;
    };

}
