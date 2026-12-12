//
// Created by Saadat Baig, 09.12.2026
//

#include "auth_controller.h"

#include <utility>


namespace CAAS
{

    using namespace drogon;

    void AuthController::login(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, false, false, [request, &registry = registry_] { return Authentication::login(request, registry); });
    }

    void AuthController::me(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [request, &registry = registry_] {
            const auto data = Authentication::authenticated(request, registry);
            if (!data) return Authentication::error(k401Unauthorized, "Administrator authentication required");

            const auto user = registry.user(data->id);
            if (!user) return Authentication::error(k401Unauthorized, "Administrator authentication required");

            Json::Value result;
            result["user"] = Authentication::user_json(*user);
            result["csrfToken"] = data->csrf;

            return Authentication::response(k200OK, result);
        });
    }

    void AuthController::logout(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [request] {
            request->session()->clear();

            return Authentication::no_content();
        });
    }

}
