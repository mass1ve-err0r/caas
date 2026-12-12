//
// Created by Ѕaadаt Baig, 09.12.2026
//

#include "routes.h"
#include "auth.h"
#include "worker_process.h"
#include "controllers/auth_controller.h"
#include "controllers/user_controller.h"
#include "controllers/function_controller.h"
#include "controllers/invocation_controller.h"
#include "controllers/health_controller.h"
#include "controllers/server_controller.h"
#include "filters/admin_filter.h"

#include <drogon/drogon.h>
#include <drogon/utils/coroutine.h>
#include <trantor/utils/ConcurrentTaskQueue.h>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string_view>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <cstdint>
#include <vector>
#endif


namespace CAAS
{
    namespace {

        using namespace drogon;
        namespace fs = std::filesystem;

        fs::path executable_path()
        {
#ifdef __APPLE__
            std::uint32_t size = 0;
            char probe[1];
            _NSGetExecutablePath(probe, &size);

            std::vector<char> path(size);
            if (_NSGetExecutablePath(path.data(), &size) != 0) {
                throw std::runtime_error("Cannot locate server executable");
            }

            return fs::canonical(path.data());
#else
            return fs::read_symlink("/proc/self/exe");
#endif
        }

        WorkerFailurePolicy failure_policy()
        {
            const char* value = std::getenv("CAAS_FORK_SERVER_FAILURE");
            if (!value || std::string_view(value) == "restart") return WorkerFailurePolicy::restart;
            if (std::string_view(value) == "shutdown") return WorkerFailurePolicy::shutdown;

            throw std::invalid_argument("CAAS_FORK_SERVER_FAILURE must be restart or shutdown");
        }

    }

    void register_routes()
    {
        static FunctionRegistry registry("functions.db");
        const auto settings = registry.settings();
        app().setThreadNum(settings.httpThreads);

        static WorkerPool pool(registry, executable_path().parent_path() / "cobol-worker", failure_policy());
        static std::mutex mutationMutex;
        static trantor::ConcurrentTaskQueue registryQueue(1, "cobol-registry");
        static trantor::ConcurrentTaskQueue executionQueue(settings.executionThreads, "cobol-execution");

        Authentication::configure_auth();

        app().registerFilter(std::make_shared<AdminFilter>(registry, pool, registryQueue));
        app().registerController(std::make_shared<HealthController>());
        app().registerController(std::make_shared<ServerController>(registry, pool, mutationMutex, registryQueue, settings));
        app().registerController(std::make_shared<AuthController>(registry, pool, mutationMutex, registryQueue));
        app().registerController(std::make_shared<UserController>(registry, pool, mutationMutex, registryQueue));
        app().registerController(std::make_shared<FunctionController>(registry, pool, mutationMutex, registryQueue));
        app().registerController(std::make_shared<InvocationController>(registry, pool, executionQueue));

        // Drogon invokes these handlers from signal context: only set a lock-free flag.
        app().setTermSignalHandler([] { pool.requestStop(); });
        app().setIntSignalHandler([] { pool.requestStop(); });

        app().registerBeginningAdvice([] {
            async_run([]() -> Task<> {
                while (app().isRunning())
                {
                    co_await sleepCoro(app().getLoop(), 0.1);
                    if (!app().isRunning()) co_return;

                    if (!pool.checkHealth()) {
                        // All known process groups have been signalled. Do not block
                        // the loop while an already-admitted SQLite mutation finishes.
                        std::unique_lock lock(mutationMutex, std::try_to_lock);
                        if (!lock) continue;
                        lock.unlock();

                        LOG_INFO << "CAAS shutdown: registry mutations closed, fork servers signalled";

                        app().quit();
                        co_return;
                    }
                }
            });
        });
    }

}
