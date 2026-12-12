//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../metrics_json.h"
#include <drogon/HttpController.h>
#include <chrono>
#include <utility>


namespace CAAS
{

    class ServerController final : public drogon::HttpController<ServerController, false>
    {
    public:
        ServerController(FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutation_mutex, trantor::ConcurrentTaskQueue& registry_queue, ServerSettings startup_settings)
            : registry_(registry), pool_(pool), mutation_mutex_(mutation_mutex), registry_queue_(registry_queue), startup_settings_(startup_settings)
        { }

        METHOD_LIST_BEGIN
        ADD_METHOD_TO(ServerController::get_info, "/admin/server/info", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(ServerController::get_metrics, "/admin/server/metrics", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(ServerController::get_settings, "/admin/server/settings", drogon::Get, "CAAS::AdminFilter");
        ADD_METHOD_TO(ServerController::update_settings, "/admin/server/settings", drogon::Patch, "CAAS::AdminFilter");
        METHOD_LIST_END

        void get_info(const drogon::HttpRequestPtr& request, DrogonCallback&& callback)
        {
            Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [this] {
                Json::Value body;
                body["version"] = "1.0.544d47";
#ifdef __linux__
                body["platform"] = "linux";
                body["cgroupsSupported"] = true;
#else
                body["platform"] = "macos";
                body["cgroupsSupported"] = false;
#endif
                body["uptimeSeconds"] = static_cast<Json::Int64>(std::chrono::duration_cast<std::chrono::seconds>(
                    std::chrono::steady_clock::now() - started_).count());
                body["accepting"] = pool_.accepting();

                return Authentication::response(drogon::k200OK, body);
            });
        }

        void get_metrics(const drogon::HttpRequestPtr& request, DrogonCallback&& callback)
        {
            Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [this] {
                Json::Value body;
                body["cgroup"] = cgroup_json(pool_.server_usage());

                return Authentication::response(drogon::k200OK, body);
            });
        }

        void get_settings(const drogon::HttpRequestPtr& request, DrogonCallback&& callback)
        {
            Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [this] {
                return Authentication::response(drogon::k200OK, settings_json(registry_.settings()));
            });
        }

        void update_settings(const drogon::HttpRequestPtr& request, DrogonCallback&& callback)
        {
            Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [this, request] {
                const auto body = request->getJsonObject();
                if (!body || !body->isObject() || body->empty()) return Authentication::error(drogon::k400BadRequest, "Expected thread settings");

                auto settings = registry_.settings();
                for (const auto& key : body->getMemberNames())
                {
                    if (!(*body)[key].isInt() || (*body)[key].asInt() < 1) return Authentication::error(drogon::k400BadRequest, "Invalid thread count");
                    if (key == "httpThreads") settings.httpThreads = (*body)[key].asInt();
                    else if (key == "executionThreads") settings.executionThreads = (*body)[key].asInt();
                    else return Authentication::error(drogon::k400BadRequest, "Unknown setting: " + key);
                }

                registry_.update_settings(settings);

                return Authentication::response(drogon::k200OK, settings_json(settings));
            });
        }

    private:
        Json::Value settings_json(const ServerSettings& configured) const
        {
            Json::Value body;
            body["configured"]["httpThreads"] = configured.httpThreads;
            body["configured"]["executionThreads"] = configured.executionThreads;
            body["active"]["httpThreads"] = startup_settings_.httpThreads;
            body["active"]["executionThreads"] = startup_settings_.executionThreads;
            body["restartRequired"] = configured.httpThreads != startup_settings_.httpThreads || configured.executionThreads != startup_settings_.executionThreads;

            return body;
        }

        FunctionRegistry& registry_;
        WorkerPool& pool_;
        std::mutex& mutation_mutex_;
        trantor::ConcurrentTaskQueue& registry_queue_;
        ServerSettings startup_settings_;
        std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    };

}
