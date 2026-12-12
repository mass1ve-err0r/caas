//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../worker_process.h"
#include <drogon/HttpController.h>


namespace CAAS
{

    class FunctionController final : public drogon::HttpController<FunctionController, false>
    {
    public:
        FunctionController(FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutation_mutex, trantor::ConcurrentTaskQueue& registry_queue)
            : registry_(registry), pool_(pool), mutation_mutex_(mutation_mutex), registry_queue_(registry_queue)
        { }

        METHOD_LIST_BEGIN
        ADD_METHOD_TO(FunctionController::list_functions, "/admin/functions", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::get_function, "/admin/functions/{1}", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::get_metrics, "/admin/functions/{1}/metrics", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::set_maintenance, "/admin/functions/{1}/maintenance", drogon::Patch, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::unload_function, "/admin/functions/{1}/unload", drogon::Post, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::upload_function, "/admin/functions", drogon::Post, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::configure_function, "/admin/functions/{1}/config", drogon::Patch, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::delete_function, "/admin/functions/{1}", drogon::Delete, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::get_access, "/admin/functions/{1}/access", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::update_access, "/admin/functions/{1}/access", drogon::Patch, "CAAS::AdminFilter");
        ADD_METHOD_TO(FunctionController::update_user_access, "/admin/functions/{1}/users/{2}", drogon::Put, drogon::Delete, "CAAS::AdminFilter");
        METHOD_LIST_END

        void list_functions(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void get_function(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void get_metrics(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void set_maintenance(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void unload_function(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void upload_function(const drogon::HttpRequestPtr& request, DrogonCallback&& callback);
        void configure_function(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void delete_function(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void get_access(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void update_access(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);
        void update_user_access(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name, std::string text);

    private:
        FunctionRegistry& registry_;
        WorkerPool& pool_;
        std::mutex& mutation_mutex_;
        trantor::ConcurrentTaskQueue& registry_queue_;
    };

}
