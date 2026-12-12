//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include <drogon/HttpRequest.h>
#include <drogon/HttpResponse.h>
#include <functional>
#include <regex>
#include <string>


namespace CAAS
{

    using DrogonCallback = std::function<void(const drogon::HttpResponsePtr&)>;

    inline drogon::HttpResponsePtr json_response(drogon::HttpStatusCode status, const Json::Value& body)
    {
        auto response = drogon::HttpResponse::newHttpJsonResponse(body);
        response->setStatusCode(status);

        return response;
    }

    inline drogon::HttpResponsePtr error_response(drogon::HttpStatusCode status, const std::string& message)
    {
        Json::Value body;
        body["error"] = message;

        return json_response(status, body);
    }

    inline bool valid_name(const std::string& name)
    {
        return std::regex_match(name, std::regex("[A-Za-z0-9][A-Za-z0-9_-]{0,63}"));
    }

}
