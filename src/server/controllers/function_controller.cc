//
// Created by Saadat Baig, 09.12.2026
//

#include "function_controller.h"
#include "../metrics_json.h"

#include "../../common/native_module.h"
#include <drogon/MultiPart.h>
#include <algorithm>
#include <charconv>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <utility>


namespace CAAS
{

    using namespace drogon;

    namespace {

        namespace fs = std::filesystem;

        Json::Value config_json(const FunctionConfig& config)
        {
            Json::Value body;
            body["ttl"] = config.ttl;
            body["memoryMaxMb"] = config.limits.memoryMaxMb;
            body["cpuMaxPercent"] = config.limits.cpuMaxPercent;
            body["tasksMax"] = config.limits.tasksMax;

            return body;
        }

        Json::Value metadata_json(const FunctionMetadata& function, WorkerPool& pool, bool include_manifest)
        {
            Json::Value body;
            body["name"] = function.name;
            body["extension"] = function.extension;
            body["binaryBytes"] = static_cast<Json::Int64>(function.binary_bytes);
            body["config"] = config_json(function.config);
            body["authEnabled"] = function.auth_enabled;
            body["maintenanceMessage"] = function.maintenance_message.empty() ? Json::Value() : Json::Value(function.maintenance_message);
            body["uri"] = "/functions/" + function.name;
            body["runtime"] = runtime_json(pool.runtime_snapshot(function.name));

            if (include_manifest) {
                Json::Value manifest;
                Json::CharReaderBuilder reader;
                std::unique_ptr<Json::CharReader> parser(reader.newCharReader());
                if (parser->parse(function.manifest.data(), function.manifest.data() + function.manifest.size(), &manifest, nullptr)) {
                    body["manifest"] = std::move(manifest);
                } else {
                    body["manifest"] = Json::Value();
                }
            }

            return body;
        }

        HttpResponsePtr upload(const HttpRequestPtr& request, FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutationMutex)
        {
            if (!pool.accepting()) return error_response(k503ServiceUnavailable, "Server shutting down");

            MultiPartParser parser;
            if (parser.parse(request) != 0 || parser.getFiles().size() != 1 ||
                parser.getFiles()[0].getItemName() != "module") {
                return error_response(k400BadRequest, "Expected one multipart file named module");
            }

            const auto& file = parser.getFiles()[0];
            const auto name = parser.getParameter<std::string>("name");
            const auto extension = fs::path(file.getFileName()).extension().string();
            const auto manifest = parser.getParameter<std::string>("manifest");
            if (!valid_name(name) || extension != moduleExtension ||
                file.fileLength() == 0 || manifest.empty() || manifest.size() > 65536) {
                return error_response(k400BadRequest, "Invalid name, module or manifest");
            }

            Json::Value definition;
            Json::CharReaderBuilder reader;
            reader["failIfExtra"] = true;
            reader["rejectDupKeys"] = true;
            std::unique_ptr<Json::CharReader> jsonReader(reader.newCharReader());
            if (!jsonReader->parse(manifest.data(), manifest.data() + manifest.size(), &definition, nullptr) ||
                !definition.isObject() || !definition["entrypoint"].isString() ||
                !std::regex_match(definition["entrypoint"].asString(), std::regex("[A-Za-z](?:[A-Za-z0-9_-]{0,61}[A-Za-z0-9])?")) ||
                !definition["parameters"].isArray() || definition["parameters"].size() > 16)
            {
                return error_response(k400BadRequest, "Invalid manifest");
            }

            int ttl = -1;
            const auto ttlText = parser.getParameter<std::string>("ttl");
            if (!ttlText.empty()) {
                const auto [end, error] = std::from_chars(ttlText.data(), ttlText.data() + ttlText.size(), ttl);
                if (error != std::errc{} || end != ttlText.data() + ttlText.size() || ttl < -1) {
                    return error_response(k400BadRequest, "TTL must be -1 or a nonnegative number of seconds");
                }
            }

            ResourceLimits limits;
            const auto parse_limit = [&](const char* name, int& value, int minimum) {
                const auto text = parser.getParameter<std::string>(name);
                if (text.empty()) return true;
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
                return error == std::errc{} && end == text.data() + text.size() && value >= minimum;
            };

            if (!parse_limit("memoryMaxMb", limits.memoryMaxMb, 1) ||
                !parse_limit("cpuMaxPercent", limits.cpuMaxPercent, 1) ||
                !parse_limit("tasksMax", limits.tasksMax, 2))
            {
                return error_response(k400BadRequest, "Resource limits must be positive integers; tasksMax must be at least 2");
            }

            FunctionAccess access;
            const auto authEnabled = parser.getParameter<std::string>("authEnabled");
            if (parser.getParameters().contains("authEnabled") && authEnabled != "true" && authEnabled != "false") {
                return error_response(k400BadRequest, "authEnabled must be true or false");
            }

            access.authEnabled = authEnabled == "true";
            const auto userIds = parser.getParameter<std::string>("userIds");
            if (parser.getParameters().contains("userIds")) {
                Json::Value ids;
                std::unique_ptr<Json::CharReader> idsReader(reader.newCharReader());
                if (!idsReader->parse(userIds.data(), userIds.data() + userIds.size(), &ids, nullptr)) {
                    return error_response(k400BadRequest, "userIds must be a JSON array");
                }

                access.userIds = Authentication::parse_user_ids(ids);
            }

            const Function function{name, extension, manifest, std::string(file.fileContent()), ttl, limits};
            {
                std::lock_guard lock(mutationMutex);
                if (!pool.accepting()) return error_response(k503ServiceUnavailable, "Server shutting down");
                if (!registry.insert(function, access)) {
                    return error_response(k409Conflict, "Function already exists");
                }
            }

            Json::Value body;
            body["name"] = name;
            body["ttl"] = ttl;
            body["config"] = config_json({ttl, limits});
            body["access"] = Authentication::access_json(access);
            body["uri"] = "/functions/" + name;
            auto response = json_response(k201Created, body);
            response->addHeader("Location", body["uri"].asString());

            return response;
        }

        HttpResponsePtr configure(const HttpRequestPtr& request, const std::string& name, FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutationMutex)
        {
            if (!pool.accepting()) return error_response(k503ServiceUnavailable, "Server shutting down");
            if (!valid_name(name)) return error_response(k400BadRequest, "Invalid function name");

            const auto patch = request->getJsonObject();
            if (!patch || !patch->isObject() || patch->empty()) {
                return error_response(k400BadRequest, "Expected a nonempty JSON configuration object");
            }

            for (const auto& key : patch->getMemberNames())
            {
                if (key != "ttl" && key != "memoryMaxMb" && key != "cpuMaxPercent" && key != "tasksMax") {
                    return error_response(k400BadRequest, "Unknown configuration field: " + key);
                }
                const int minimum = key == "ttl" ? -1 : (key == "tasksMax" ? 2 : 1);
                if (!(*patch)[key].isInt() || (*patch)[key].asInt() < minimum) {
                    return error_response(k400BadRequest, "Invalid configuration field: " + key);
                }
            }
            std::lock_guard lock(mutationMutex);
            if (!pool.accepting()) return error_response(k503ServiceUnavailable, "Server shutting down");

            auto config = registry.config(name);
            if (!config) return error_response(k404NotFound, "Function not found");
            if (patch->isMember("ttl")) config->ttl = (*patch)["ttl"].asInt();
            if (patch->isMember("memoryMaxMb")) config->limits.memoryMaxMb = (*patch)["memoryMaxMb"].asInt();
            if (patch->isMember("cpuMaxPercent")) config->limits.cpuMaxPercent = (*patch)["cpuMaxPercent"].asInt();
            if (patch->isMember("tasksMax")) config->limits.tasksMax = (*patch)["tasksMax"].asInt();

            const auto status = pool.configure(name, *config);
            if (status == WorkerStatus::notFound) return error_response(k404NotFound, "Function not found");
            if (status == WorkerStatus::transportFailed) return error_response(k503ServiceUnavailable, "Server shutting down");
            if (status == WorkerStatus::failed) {
                return error_response(k503ServiceUnavailable, "Configuration persisted; running instance discarded after cgroup update failure");
            }

            return json_response(k200OK, config_json(*config));
        }

    }

    void FunctionController::list_functions(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [&registry = registry_, &pool = pool_] {
            Json::Value result(Json::arrayValue);
            for (const auto& function : registry.metadata()) result.append(metadata_json(function, pool, false));

            return Authentication::response(k200OK, result);
        });
    }

    void FunctionController::get_function(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [name, &registry = registry_, &pool = pool_] {
            const auto functions = registry.metadata(name);
            if (functions.empty()) return Authentication::error(k404NotFound, "Function not found");

            auto body = metadata_json(functions.front(), pool, true);
            if (const auto access = registry.access(name)) body["access"] = Authentication::access_json(*access);

            return Authentication::response(k200OK, body);
        });
    }

    void FunctionController::get_metrics(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [name, &registry = registry_, &pool = pool_] {
            if (!registry.exists(name)) return Authentication::error(k404NotFound, "Function not found");

            Json::Value body;
            body["name"] = name;
            body["runtime"] = runtime_json(pool.runtime_snapshot(name));

            return Authentication::response(k200OK, body);
        });
    }

    void FunctionController::set_maintenance(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [request, name, &registry = registry_] {
            const auto body = request->getJsonObject();
            if (!body || !body->isObject() || body->size() != 1 || !body->isMember("message") ||
                (!(*body)["message"].isNull() && !(*body)["message"].isString())) {
                return Authentication::error(k400BadRequest, "Expected message (nonempty string or null)");
            }

            const auto& value = (*body)["message"];
            const auto message = value.isNull() ? std::string{} : value.asString();
            if (!value.isNull() && (message.empty() || message.size() > 512 || message.find('\0') != std::string::npos)) {
                return Authentication::error(k400BadRequest, "Maintenance message must contain 1–512 bytes without NUL");
            }

            if (!registry.set_maintenance(name, message)) return Authentication::error(k404NotFound, "Function not found");

            Json::Value result;
            result["name"] = name;
            result["maintenanceMessage"] = value;

            return Authentication::response(k200OK, result);
        });
    }

    void FunctionController::unload_function(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [name, &pool = pool_] {
            const auto status = pool.unload(name);
            if (status == WorkerStatus::notFound) return Authentication::error(k404NotFound, "Function not found");
            if (status != WorkerStatus::completed) return Authentication::error(k503ServiceUnavailable, "Server shutting down");

            return Authentication::no_content();
        });
    }

    void FunctionController::upload_function(const HttpRequestPtr& request, DrogonCallback&& callback)
    {
        if (!pool_.accepting()) {
            callback(error_response(k503ServiceUnavailable, "Server shutting down"));
            return;
        }

        registry_queue_.runTaskInQueue([request, callback = std::move(callback), &registry = registry_, &pool = pool_, &mutationMutex = mutation_mutex_] {
            try {
                if (auto denied = Authentication::require_admin(request, registry)) {
                    callback(denied);
                    return;
                }

                callback(upload(request, registry, pool, mutationMutex));
            } catch (const std::invalid_argument& error) {
                callback(error_response(k400BadRequest, error.what()));
            } catch (const std::exception& error) {
                LOG_ERROR << error.what();
                callback(error_response(k500InternalServerError, "Internal upload error"));
            }
        });
    }

    void FunctionController::configure_function(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        if (!pool_.accepting()) {
            callback(error_response(k503ServiceUnavailable, "Server shutting down"));
            return;
        }

        registry_queue_.runTaskInQueue([request, name = std::move(name), callback = std::move(callback), &registry = registry_, &pool = pool_, &mutationMutex = mutation_mutex_] {
            try {
                if (auto denied = Authentication::require_admin(request, registry)) {
                    callback(denied);
                    return;
                }

                callback(configure(request, name, registry, pool, mutationMutex));
            } catch (const std::exception& error) {
                LOG_ERROR << error.what();
                callback(error_response(k500InternalServerError, "Internal configuration error"));
            }
        });
    }

    void FunctionController::delete_function(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        if (!pool_.accepting()) {
            callback(error_response(k503ServiceUnavailable, "Server shutting down"));
            return;
        }
        if (!valid_name(name)) {
            callback(error_response(k400BadRequest, "Invalid function name"));
            return;
        }

        registry_queue_.runTaskInQueue([request, name = std::move(name), callback = std::move(callback), &registry = registry_, &pool = pool_, &mutationMutex = mutation_mutex_] {
            HttpResponsePtr response;
            try {
                if (auto denied = Authentication::require_admin(request, registry)) {
                    callback(denied);
                    return;
                }

                WorkerStatus status;
                {
                    std::lock_guard lock(mutationMutex);
                    status = pool.erase(name);
                }

                if (status == WorkerStatus::notFound) {
                    response = error_response(k404NotFound, "Function not found");
                } else if (status == WorkerStatus::transportFailed) {
                    response = error_response(k503ServiceUnavailable, "Server shutting down");
                } else {
                    response = HttpResponse::newHttpResponse();
                    response->setStatusCode(k204NoContent);
                }
            } catch (const std::exception& error) {
                LOG_ERROR << error.what();
                response = error_response(k500InternalServerError, "Internal deletion error");
            }

            callback(response);
        });
    }

    void FunctionController::get_access(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, false, [name, &registry = registry_] {
            const auto access = registry.access(name);
            if (!access) return Authentication::error(k404NotFound, "Function not found");

            return Authentication::response(k200OK, Authentication::access_json(*access));
        });
    }

    void FunctionController::update_access(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [request, name, &registry = registry_] {
            auto access = registry.access(name);
            if (!access) return Authentication::error(k404NotFound, "Function not found");

            const auto body = request->getJsonObject();
            if (!body || !body->isObject() || body->empty()) return Authentication::error(k400BadRequest, "Expected an access configuration object");

            for (const auto& key : body->getMemberNames())
            {
                if (key == "authEnabled" && (*body)[key].isBool()) access->authEnabled = (*body)[key].asBool();
                else if (key == "userIds") access->userIds = Authentication::parse_user_ids((*body)[key]);

                else return Authentication::error(k400BadRequest, "Invalid access field: " + key);
            }

            if (!registry.updateAccess(name, *access)) return Authentication::error(k404NotFound, "Function not found");

            return Authentication::response(k200OK, Authentication::access_json(*access));
        });
    }

    void FunctionController::update_user_access(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name, std::string text)
    {
        Authentication::dispatch(registry_queue_, request, std::move(callback), registry_, pool_, mutation_mutex_, true, true, [request, name, text, &registry = registry_] {
            const auto id = Authentication::parse_id(text);
            if (!id) return Authentication::error(k400BadRequest, "Invalid user ID");

            auto access = registry.access(name);
            if (!access) return Authentication::error(k404NotFound, "Function not found");

            if (request->method() == Put) {
                if (!registry.user(*id)) return Authentication::error(k404NotFound, "User not found");
                if (std::find(access->userIds.begin(), access->userIds.end(), *id) == access->userIds.end()) access->userIds.push_back(*id);

                std::sort(access->userIds.begin(), access->userIds.end());
            } else {
                std::erase(access->userIds, *id);
            }

            if (!registry.updateAccess(name, *access)) return Authentication::error(k404NotFound, "Function not found");

            return Authentication::response(k200OK, Authentication::access_json(*access));
        });
    }

}
