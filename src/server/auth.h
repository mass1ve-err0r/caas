//
// Created by Ѕаadat Baig, 09.12.2026
//

#pragma once

#include "function_registry.h"
#include "http_helpers.h"

#include <chrono>
#include <trantor/utils/ConcurrentTaskQueue.h>


namespace CAAS
{

    class WorkerPool;

    namespace Authentication
    {

        struct Credentials
        {
            std::optional<User> user;
            bool rateLimited = false;
        };

        struct AdminSession
        {
            std::int64_t id;
            std::string passwordHash;
            std::string csrf;
            std::string previousId;
            std::chrono::steady_clock::time_point expires;
        };

        drogon::HttpResponsePtr response(drogon::HttpStatusCode code, const Json::Value& body);
        drogon::HttpResponsePtr error(drogon::HttpStatusCode code, const std::string& message);
        drogon::HttpResponsePtr no_content();
        bool valid_username(const std::string& value);
        bool valid_password(const std::string& value);
        std::string hash_password(const std::string& password);
        Json::Value user_json(const User& user);
        std::optional<AdminSession> authenticated(const drogon::HttpRequestPtr& request, FunctionRegistry& registry);
        drogon::HttpResponsePtr login(const drogon::HttpRequestPtr& request, FunctionRegistry& registry);
        std::optional<std::int64_t> parse_id(const std::string& text);

        // A null response means authorization succeeded.
        drogon::HttpResponsePtr require_admin(const drogon::HttpRequestPtr& request, FunctionRegistry& registry);
        Credentials authenticate_invocation(const drogon::HttpRequestPtr& request, FunctionRegistry& registry);
        drogon::HttpResponsePtr invocation_denied(const std::optional<InvocationAccess>& access, const Credentials& credentials);
        Json::Value access_json(const FunctionAccess& access);
        std::vector<std::int64_t> parse_user_ids(const Json::Value& value);
        void dispatch(trantor::ConcurrentTaskQueue& queue, const drogon::HttpRequestPtr& request, DrogonCallback&& callback, FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutationMutex, bool protectedRoute, bool mutation, std::function<drogon::HttpResponsePtr()> action);
        void configure_auth();
        int create_admin(const std::string& username);

    }

}
