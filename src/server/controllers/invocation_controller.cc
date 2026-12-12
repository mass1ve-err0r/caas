//
// Created by Saadat Baig, 09.12.2026
//

#include "invocation_controller.h"

#include <drogon/utils/coroutine.h>
#include <trantor/net/TcpConnection.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <utility>


namespace CAAS
{

    using namespace drogon;

    namespace {

        namespace fs = std::filesystem;

        struct RequestLifetime
        {
            std::atomic<bool> cancelled{false};
            std::atomic<bool> finished{false};
        };

        // Read Trantor's connection state only on its owning event loop.
        Task<> watch_disconnect(HttpRequestPtr request, std::shared_ptr<RequestLifetime> lifetime, trantor::EventLoop* loop)
        {
            while (!lifetime->finished)
            {
                if (!request->connected()) {
                    lifetime->cancelled = true;
                    co_return;
                }

                co_await sleepCoro(loop, 0.05);
            }
        }

        HttpResponsePtr invoke_function(const HttpRequestPtr& request, const std::string& name, WorkerPool& pool, FunctionRegistry& registry, const RequestLifetime& lifetime)
        {
            if (lifetime.cancelled) return nullptr;
            if (!pool.accepting()) return error_response(k503ServiceUnavailable, "Server shutting down");
            if (!valid_name(name)) return Authentication::error(k501NotImplemented, "Invalid function name");

            // Maintenance precedes method, input and credential validation. The same
            // admission policy is checked again under the existing worker slot lock.
            Authentication::Credentials credentials;
            const auto initialAccess = registry.invocationAccess(name, std::nullopt);
            if (!initialAccess || !initialAccess->maintenance_message.empty()) {
                return Authentication::invocation_denied(initialAccess, credentials);
            }

            if (request->method() != Post || request->isHead()) {
                return Authentication::error(k501NotImplemented, "Only POST invocation is supported");
            }
            if (request->body().size() > 131072 || !request->getJsonObject() || !request->getJsonObject()->isObject()) {
                return Authentication::error(k501NotImplemented, "Expected a JSON input object");
            }

            // Verify credentials outside the worker slot lock.
            if (initialAccess->authEnabled) {
                credentials = Authentication::authenticate_invocation(request, registry);
                if (auto rejected = Authentication::invocation_denied(registry.invocationAccess(name, credentials.user), credentials)) return rejected;
            }
            HttpResponsePtr denied;

            TemporaryDirectory directory;
            writeFile(directory.path / "input.json", request->body());

            const auto status = pool.invoke(name, directory.path, [&] { return lifetime.cancelled.load(); }, [&] {
                denied = Authentication::invocation_denied(registry.invocationAccess(name, credentials.user), credentials);
                return !denied;
            });

            if (denied) return denied;
            if (status == WorkerStatus::cancelled) return nullptr;
            if (status == WorkerStatus::transportFailed) {
                return error_response(k503ServiceUnavailable, "Fork server unavailable");
            }
            if (status == WorkerStatus::notFound) {
                return Authentication::error(k501NotImplemented, "Function not available");
            }
            if (status == WorkerStatus::timedOut) {
                return error_response(k504GatewayTimeout, "COBOL execution timed out");
            }
            if (status == WorkerStatus::failed) {
                return error_response(k422UnprocessableEntity, "COBOL worker failed to load or terminated abnormally");
            }

            const auto outputPath = directory.path / "result.json";
            std::error_code error;
            const auto size = fs::file_size(outputPath, error);
            if (error || size > 1024 * 1024) {
                return error_response(k422UnprocessableEntity, "Worker returned no valid result");
            }

            std::ifstream output(outputPath);
            Json::Value envelope;
            Json::CharReaderBuilder reader;
            reader["failIfExtra"] = true;
            if (!Json::parseFromStream(reader, output, &envelope, nullptr) || !envelope.isObject() ||
                !envelope["status"].isInt() || !envelope["body"].isObject()) {
                return error_response(k422UnprocessableEntity, "Worker returned invalid JSON");
            }

            const int code = envelope["status"].asInt();
            if (code != 200 && code != 400 && code != 422 && code != 500) {
                return error_response(k422UnprocessableEntity, "Worker returned invalid status");
            }
            if (code == 400) return Authentication::response(k501NotImplemented, envelope["body"]);

            return json_response(static_cast<HttpStatusCode>(code), envelope["body"]);
        }

    }

    void InvocationController::invoke(const HttpRequestPtr& request, DrogonCallback&& callback, std::string name)
    {
        if (!pool_.accepting()) {
            callback(error_response(k503ServiceUnavailable, "Server shutting down"));
            return;
        }

        auto connection = request->getConnectionPtr().lock();
        if (!connection || !request->connected()) return;
        auto lifetime = std::make_shared<RequestLifetime>();
        auto* loop = connection->getLoop();

        async_run([request, lifetime, loop] { return watch_disconnect(request, lifetime, loop); });

        execution_queue_.runTaskInQueue([request, lifetime, name = std::move(name), callback = std::move(callback), &registry = registry_, &pool = pool_] {
            HttpResponsePtr response;
            try {
                response = invoke_function(request, name, pool, registry, *lifetime);
            } catch (const std::exception& error) {
                LOG_ERROR << error.what();
                response = error_response(k500InternalServerError, "Internal execution error");
            }
            lifetime->finished = true;

            if (response && !lifetime->cancelled) callback(response);
        });
    }

}
