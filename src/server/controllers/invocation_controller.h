//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../auth.h"
#include "../worker_process.h"
#include <drogon/HttpController.h>


namespace CAAS
{

    class InvocationController final : public drogon::HttpController<InvocationController, false>
    {
    public:
        InvocationController(FunctionRegistry& registry, WorkerPool& pool, trantor::ConcurrentTaskQueue& execution_queue)
            : registry_(registry), pool_(pool), execution_queue_(execution_queue)
        { }

        METHOD_LIST_BEGIN
        ADD_METHOD_TO(InvocationController::invoke, "/functions/{1}", drogon::Post, drogon::Get, drogon::Head, drogon::Put, drogon::Delete, drogon::Patch, drogon::Propfind, drogon::Mkcol, drogon::Copy, drogon::Move);
        METHOD_LIST_END

        void invoke(const drogon::HttpRequestPtr& request, DrogonCallback&& callback, std::string name);

    private:
        FunctionRegistry& registry_;
        WorkerPool& pool_;
        trantor::ConcurrentTaskQueue& execution_queue_;
    };

}
