//
// Created by Saadat Baig, 09.12.2026
//

#include "user_controller.h"

#include <utility>


namespace CAAS
{

    using namespace drogon;

    void UserController::list_users(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [&registry = registry_] {
            Json::Value result(Json::arrayValue);
            for (const auto& user : registry.users()) result.append(Authentication::user_json(user));

            return Authentication::response(k200OK, result);
        });
    }

    void UserController::create_user(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [request, &registry = registry_] {

            const auto body = request->getJsonObject();
            if (!body || !body->isObject() || !(*body)["username"].isString() || !(*body)["password"].isString() ||
                (body->isMember("admin") && !(*body)["admin"].isBool())) return Authentication::error(k400BadRequest, "Invalid user object");

            const auto username = (*body)["username"].asString();

            const auto password = (*body)["password"].asString();
            if (!Authentication::valid_username(username) || !Authentication::valid_password(password)) return Authentication::error(k400BadRequest, "Invalid username or password (12–1024 bytes)");
            if (!registry.createUser(username, Authentication::hash_password(password), body->get("admin", false).asBool())) return Authentication::error(k409Conflict, "User already exists");

            return Authentication::response(k201Created, Authentication::user_json(*registry.user(username)));
        });
    }

    void UserController::delete_user(const HttpRequestPtr& request, DrogonCallback&& callback, std::string text)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [text, &registry = registry_] {
            const auto id = Authentication::parse_id(text);
            if (!id) return Authentication::error(k400BadRequest, "Invalid user ID");

            if (!registry.user(*id)) return Authentication::error(k404NotFound, "User not found");

            if (!registry.deleteUser(*id)) return Authentication::error(k409Conflict, "Cannot delete the last administrator");

            return Authentication::no_content();
        });
    }

    void UserController::change_password(const HttpRequestPtr& request, DrogonCallback&& callback, std::string text)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [request, text, &registry = registry_] {
            const auto id = Authentication::parse_id(text);

            const auto body = request->getJsonObject();
            if (!id || !body || !body->isObject() || !(*body)["password"].isString() || !Authentication::valid_password((*body)["password"].asString())) {
                return Authentication::error(k400BadRequest, "Invalid user ID or password (12–1024 bytes)");
            }

            if (!registry.user(*id)) return Authentication::error(k404NotFound, "User not found");
            if (!registry.changePassword(*id, Authentication::hash_password((*body)["password"].asString()))) return Authentication::error(k404NotFound, "User not found");

            return Authentication::no_content();
        });
    }

}
