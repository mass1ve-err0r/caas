//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../worker_process.h"
#include <drogon/HttpFilter.h>
#include <exception>
#include <string_view>
#include <utility>


namespace CAAS
{

    class AdminFilter final : public drogon::HttpFilter<AdminFilter, false>
    {
    public:
        AdminFilter(FunctionRegistry& registry, WorkerPool& pool, trantor::ConcurrentTaskQueue& registry_queue)
            : registry_(registry), pool_(pool), registry_queue_(registry_queue)
        { }

        void doFilter(const drogon::HttpRequestPtr& request, drogon::FilterCallback&& reject, drogon::FilterChainCallback&& next) override
        {
            using namespace drogon;

            const auto pattern = request->matchedPathPattern();
            const bool upload = pattern == "/admin/functions" && request->method() == Post;
            const bool configure = pattern == "/admin/functions/{1}/config" && request->method() == Patch;
            const bool erase = pattern == "/admin/functions/{1}" && request->method() == Delete;

            if ((upload || configure || erase) && !pool_.accepting()) {
                reject(error_response(k503ServiceUnavailable, "Server shutting down"));
                return;
            }
            if (erase) {
                const auto& params = request->getRoutingParameters();
                if (params.empty() || !valid_name(params.front())) {
                    reject(error_response(k400BadRequest, "Invalid function name"));
                    return;
                }
            }

            // Never query SQLite on the HTTP event loop. Drogon resumes the filter
            // chain on that loop. Controllers recheck authorization in the queued
            // operation so revocation between these two dispatches cannot bypass it.
            registry_queue_.runTaskInQueue([request, &registry = registry_, upload, configure, erase, reject = std::move(reject), next = std::move(next)] {
                HttpResponsePtr denied;
                try {
                    denied = Authentication::require_admin(request, registry);
                } catch (const std::exception& error) {
                    LOG_ERROR << error.what();
                    if (upload) denied = error_response(k500InternalServerError, "Internal upload error");
                    else if (configure) denied = error_response(k500InternalServerError, "Internal configuration error");
                    else if (erase) denied = error_response(k500InternalServerError, "Internal deletion error");
                    else denied = Authentication::error(k500InternalServerError, "Internal management error");
                }

                if (denied) {
                    reject(denied);
                    return;
                }

                next();
            });
        }

    private:
        FunctionRegistry& registry_;
        WorkerPool& pool_;
        trantor::ConcurrentTaskQueue& registry_queue_;
    };

}
