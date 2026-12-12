//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../worker_process.h"
#include <drogon/HttpController.h>


namespace CAAS
{

    class UserController final : public drogon::HttpController<UserController, false>
    {
    public:
        UserController(FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutation_mutex, trantor::ConcurrentTaskQueue& registry_queue)
            : registry_(registry), pool_(pool), mutation_mutex_(mutation_mutex), registry_queue_(registry_queue)
        { }

        METHOD_LIST_BEGIN
        ADD_METHOD_TO(UserController::list_users, "/admin/users", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(UserController::create_user, "/admin/users", drogon::Post, "CAAS::AdminFilter");
        ADD_METHOD_TO(UserController::delete_user, "/admin/users/{1}", drogon::Delete, "CAAS::AdminFilter");
        ADD_METHOD_TO(UserController::change_password, "/admin/users/{1}/password", drogon::Put, "CAAS::AdminFilter");
        METHOD_LIST_END

        void list_users(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void create_user(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void delete_user(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string text);
        void change_password(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string text);

    private:
        FunctionRegistry& registry_;
        WorkerPool& pool_;
        std::mutex& mutation_mutex_;
        trantor::ConcurrentTaskQueue& registry_queue_;
    };

}
