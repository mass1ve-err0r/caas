//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "../http_helpers.h"
#include <drogon/HttpController.h>


namespace CAAS
{

    class HealthController final : public drogon::HttpController<HealthController, false>
    {
    public:
        METHOD_LIST_BEGIN
        ADD_METHOD_TO(HealthController::health, "/health", drogon::Get);
        METHOD_LIST_END

        void health(const drogon::HttpRequestPtr&, DrogonCallback&& callback)
        {
            auto response = drogon::HttpResponse::newHttpResponse();
            response->setContentTypeString("text/plain; charset=utf-8");
            response->setBody("愛してる");

            callback(response);
        }
    };

}
