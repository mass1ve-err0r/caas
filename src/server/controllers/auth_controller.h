//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../worker_process.h"
#include <drogon/HttpController.h>


namespace CAAS
{

    class AuthController final : public drogon::HttpController<AuthController, false>
    {
    public:
        AuthController(FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutation_mutex, trantor::ConcurrentTaskQueue& registry_queue)
            : registry_(registry), pool_(pool), mutation_mutex_(mutation_mutex), registry_queue_(registry_queue)
        { }

        METHOD_LIST_BEGIN
        ADD_METHOD_TO(AuthController::login, "/admin/auth/login", drogon::Post);
        ADD_METHOD_TO(AuthController::me, "/admin/auth/me", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(AuthController::logout, "/admin/auth/logout", drogon::Post, "CAAS::AdminFilter");
        METHOD_LIST_END

        void login(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void me(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void logout(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);

    private:
        FunctionRegistry& registry_;
        WorkerPool& pool_;
        std::mutex& mutation_mutex_;
        trantor::ConcurrentTaskQueue& registry_queue_;
    };

}
