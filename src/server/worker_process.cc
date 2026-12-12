//
// Created by Saadat Baig, 09.12.2026
//

#include "worker_process.h"
#include "function_cgroup.h"
#include "../common/ipc.h"

#include <csignal>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <vector>
#include <cstdlib>
#include <fstream>
#include <map>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>

extern char** environ;


namespace CAAS
{
    namespace {

        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;

        enum class InstanceState
        {
            loading,
            ready,
            stopped
        };

        struct Instance
        {
            TemporaryDirectory directory;
            FunctionCgroup group;
            pid_t pid = -1;
            InstanceState state = InstanceState::loading;
            int ttl;
            int probeFd = -1;
            Clock::time_point nextProbe = Clock::now() + 2s;
            Clock::time_point probeDeadline{};
            Clock::time_point lastUsed = Clock::now();
            Clock::time_point nextKill{};
            bool startupRejected = false;

            Instance(const Function& function, const std::filesystem::path& executable, const std::filesystem::path& root) : group(root, function), ttl(function.ttl)
            {
                writeFile(directory.path / ("module" + function.extension), function.binary);
                writeFile(directory.path / "manifest.json", function.manifest);

                auto command = executable.string();
                auto path = directory.path.string();
                auto host = std::to_string(getpid());
                auto cgroup = group.path().string();
                char* args[] = {command.data(), path.data(), host.data(), cgroup.data(), nullptr};

                posix_spawnattr_t attributes;
                if (posix_spawnattr_init(&attributes) != 0) {
                    throw std::runtime_error("Cannot initialize worker attributes");
                }

                posix_spawn_file_actions_t actions;
                if (posix_spawn_file_actions_init(&actions) != 0) {
                    posix_spawnattr_destroy(&attributes);
                    throw std::runtime_error("Cannot initialize worker actions");
                }

                int error = posix_spawnattr_setpgroup(&attributes, 0);
                short flags = POSIX_SPAWN_SETPGROUP;
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
                flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
                if (!error) error = posix_spawnattr_setflags(&attributes, flags);
                if (!error) error = posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
                if (!error) error = posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
#ifdef __GLIBC__
#if __GLIBC_PREREQ(2, 34)
                if (!error) error = posix_spawn_file_actions_addclosefrom_np(&actions, 3);
#endif
#endif
                if (!error) error = posix_spawn(&pid, command.c_str(), &actions, &attributes, args, environ);
                posix_spawn_file_actions_destroy(&actions);
                posix_spawnattr_destroy(&attributes);

                if (error) {
                    pid = -1;
                    throw std::runtime_error("Cannot start fork server");
                }
            }

            ~Instance()
            {
                terminate();
                reap();
            }

            void terminate()
            {
                if (state == InstanceState::stopped) return;
                state = InstanceState::stopped;

                if (probeFd >= 0) {
                    close(probeFd);
                    probeFd = -1;
                }

                if (pid > 0) {
                    // Signal the whole group before releasing ownership of its leader PID.
                    kill(-pid, SIGKILL);
                }

                group.kill();
                nextKill = Clock::now() + 10s;
            }

            bool reap()
            {
                if (pid > 0) {
                    pid_t result;
                    do {
                        result = waitpid(pid, nullptr, WNOHANG);
                    } while (result < 0 && errno == EINTR);
                    if (result == pid || (result < 0 && errno == ECHILD)) pid = -1;
                }
                if (pid <= 0 && group.remove()) return true;

                if (Clock::now() >= nextKill) {
                    if (pid > 0) kill(-pid, SIGKILL);
                    group.kill();
#ifdef __linux__
                    std::fprintf(stderr, "CAAS: CRITICAL: function cgroup still not empty after SIGKILL; retrying\n");
#else
                    std::fprintf(stderr, "CAAS: CRITICAL: fork server not reaped after SIGKILL; retrying\n");
#endif
                    nextKill = Clock::now() + 10s;
                }

                return false;
            }

            bool alive()
            {
                if (state == InstanceState::stopped) return false;

                siginfo_t info{};
                int result;
                do {
                    result = waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
                } while (result < 0 && errno == EINTR);

                if (result < 0 && errno == ECHILD) {
                    // Already reaped elsewhere: the numeric PID is no longer ours to signal.
                    pid = -1;
                    return false;
                }

                if (result < 0 || info.si_pid != 0) {
                    startupRejected = state == InstanceState::loading && result == 0 && info.si_code == CLD_EXITED && info.si_status == IPC::startupRejected;
                    return false;
                }

                return true;
            }

            WorkerStatus ready(const std::function<bool()>& interrupted)
            {
                const auto deadline = Clock::now() + 5s;

                while (Clock::now() < deadline)
                {
                    if (interrupted()) return WorkerStatus::cancelled;
                    if (!alive()) return startupRejected ? WorkerStatus::failed : WorkerStatus::transportFailed;
                    if (std::filesystem::exists(directory.path / "worker.sock")) {
                        state = InstanceState::ready;
                        nextProbe = Clock::now() + 2s;

                        return WorkerStatus::completed;
                    }

                    std::this_thread::sleep_for(5ms);
                }

                return WorkerStatus::transportFailed;
            }

            bool heartbeat()
            {
                const auto now = Clock::now();
                if (now < nextProbe) return true;
                if (probeDeadline == Clock::time_point{}) probeDeadline = now + 1s;
                if (probeFd < 0) {
                    probeFd = IPC::connectLocal(IPC::address(directory.path / "worker.sock"));
                    if (probeFd >= 0 && !IPC::sendAll(probeFd, IPC::ping)) {
                        close(probeFd);
                        probeFd = -1;
                    }
                }

                if (probeFd >= 0) {
                    char reply;
                    const auto received = recv(probeFd, &reply, 1, MSG_DONTWAIT);
                    if (received == 1 && reply == IPC::pong) {
                        close(probeFd);
                        probeFd = -1;
                        probeDeadline = {};
                        nextProbe = now + 2s;

                        return true;
                    }

                    if (received >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) return false;
                }

                return now < probeDeadline;
            }

            WorkerStatus invoke(const std::filesystem::path& request, const std::function<bool()>& cancelled) const
            {
                const auto address = IPC::address(directory.path / "worker.sock");
                const auto deadline = Clock::now() + 2s;
                int fd = -1;

                do {
                    if (cancelled()) return WorkerStatus::cancelled;
                    fd = IPC::connectLocal(address);
                    if (fd >= 0) break;
                    std::this_thread::sleep_for(5ms);
                } while (Clock::now() < deadline);

                if (fd < 0) return WorkerStatus::transportFailed;
                if (cancelled()) {
                    close(fd);
                    return WorkerStatus::cancelled;
                }

                if (!IPC::sendAll(fd, request.string() + "\n")) {
                    close(fd);
                    return WorkerStatus::transportFailed;
                }

                bool abandoning = false;
                auto responseDeadline = Clock::now() + 8s;
                auto status = WorkerStatus::transportFailed;

                while (Clock::now() < responseDeadline)
                {
                    if (!abandoning && cancelled()) {
                        abandoning = true;
                        // The worker acknowledges cancellation only after SIGKILL + waitpid.
                        if (shutdown(fd, SHUT_WR) != 0) break;
                        responseDeadline = Clock::now() + 1s;
                    }

                    pollfd event{fd, POLLIN, 0};

                    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(responseDeadline - Clock::now());
                    const int result = poll(&event, 1, static_cast<int>(std::clamp<std::int64_t>(left.count(), 0, 25)));
                    if (result < 0 && errno == EINTR) continue;
                    if (result < 0) break;
                    if (result == 0) continue;

                    char reply;
                    const auto received = recv(fd, &reply, 1, 0);
                    if (received < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
                    if (received != 1) break;
                    if (reply == IPC::completed) status = WorkerStatus::completed;
                    else if (reply == IPC::failed) status = WorkerStatus::failed;
                    else if (reply == IPC::timedOut) status = WorkerStatus::timedOut;
                    else if (reply == IPC::cancelled) status = WorkerStatus::cancelled;
                    if (abandoning && status != WorkerStatus::transportFailed) status = WorkerStatus::cancelled;

                    break;
                }

                close(fd);
                return status;
            }
        };

    }

    TemporaryDirectory::TemporaryDirectory()
    {
        char pattern[] = "/tmp/caas-XXXXXX";
        const char* directory = mkdtemp(pattern);
        if (!directory) {
            throw std::runtime_error("Cannot create temporary directory");
        }

        path = directory;
    }

    TemporaryDirectory::~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }

    void writeFile(const std::filesystem::path& path, std::string_view content)
    {
        std::ofstream file(path, std::ios::binary);
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.close();

        if (!file) throw std::runtime_error("Cannot write request file");
    }

    struct WorkerPool::State
    {
        struct Slot
        {
            std::mutex mutex;
            std::shared_ptr<Instance> instance;
        };

        FunctionRegistry& registry;
        std::filesystem::path executable;
        WorkerFailurePolicy failurePolicy;
        std::filesystem::path cgroupRoot;
        std::atomic<bool> stopping{false};
        std::mutex mutex;
        std::map<std::string, std::shared_ptr<Slot>> slots;
        std::mutex retiredMutex;
        std::vector<std::shared_ptr<Instance>> retired;
        std::jthread reaper;

        State(FunctionRegistry& registry, std::filesystem::path executable, WorkerFailurePolicy policy)
            : registry(registry),
              executable(std::move(executable)),
              failurePolicy(policy),
              cgroupRoot(prepareCgroupRoot()),
              reaper([this](std::stop_token stop) {
                  while (!stop.stop_requested())
                  {
                      std::this_thread::sleep_for(100ms);
                      for (const auto& slot : snapshot())
                      {
                          std::unique_lock lock(slot->mutex, std::try_to_lock);
                          if (!lock || !slot->instance) continue;
                          auto& instance = slot->instance;
                          if (!instance->alive()) {
                              fault(*slot);
                          } else if (instance.use_count() == 1 && instance->ttl >= 0 &&
                                     Clock::now() - instance->lastUsed >= std::chrono::seconds(instance->ttl))
                          {
                              retire(*slot);
                          }
                      }
                      reapRetired();
                      pruneSlots();
                  }
              })
        { }

        ~State()
        {
            stopping = true;
            reaper.request_stop();
            reaper.join();

            // Callers must have finished before destroying the pool.
            for (const auto& slot : snapshot())
            {
                std::lock_guard lock(slot->mutex);
                retire(*slot);
            }

            reapRetired();
        }

        // Called with the slot locked; keep killed instances alive until reaped.
        void retire(Slot& slot)
        {
            if (!slot.instance) return;
            slot.instance->terminate();
            std::lock_guard lock(retiredMutex);

            retired.push_back(std::move(slot.instance));
        }

        void reapRetired()
        {
            std::vector<std::shared_ptr<Instance>> pending;
            {
                std::lock_guard lock(retiredMutex);
                pending.swap(retired);
            }

            std::erase_if(pending, [](const auto& instance) { return instance->reap(); });

            if (!pending.empty()) {
                std::lock_guard lock(retiredMutex);
                for (auto& instance : pending) retired.push_back(std::move(instance));
            }
        }

        void pruneSlots()
        {
            std::lock_guard lock(mutex);

            std::erase_if(slots, [](const auto& entry) {
                const auto& slot = entry.second;

                if (slot.use_count() != 1) {
                    return false;
                }

                std::lock_guard slotLock(slot->mutex);
                return !slot->instance;
            });
        }

        std::shared_ptr<Slot> getSlot(const std::string& name)
        {
            {
                std::lock_guard lock(mutex);
                const auto it = slots.find(name);
                if (it != slots.end()) return it->second;
            }

            // Do not retain slots for arbitrary unknown names or read BLOBs here.
            if (!registry.exists(name)) return nullptr;
            std::lock_guard lock(mutex);

            return slots.try_emplace(name, std::make_shared<Slot>()).first->second;
        }

        std::vector<std::shared_ptr<Slot>> snapshot()
        {
            std::lock_guard lock(mutex);
            std::vector<std::shared_ptr<Slot>> result;
            for (const auto& [name, slot] : slots) result.push_back(slot);

            return result;
        }

        // Called with this slot locked. Stale completions never invalidate replacements.
        void fault(Slot& slot)
        {
            if (!slot.instance) return;
            std::fprintf(stderr, "CAAS: fork server lost; discarding loaded instance\n");
            if (failurePolicy == WorkerFailurePolicy::shutdown) stopping = true;

            retire(slot);
        }

        bool stopAll()
        {
            bool allSignalled = true;
            for (const auto& slot : snapshot())
            {
                std::unique_lock lock(slot->mutex, std::try_to_lock);
                if (!lock) {
                    allSignalled = false;
                    continue;
                }

                retire(*slot);
            }

            return allSignalled;
        }
    };

    WorkerPool::WorkerPool(FunctionRegistry& registry, std::filesystem::path executable, WorkerFailurePolicy policy)
        : state_(std::make_unique<State>(registry, std::move(executable), policy))
        { }

    WorkerPool::~WorkerPool() = default;

    void WorkerPool::requestStop() noexcept
    {
        static_assert(std::atomic<bool>::is_always_lock_free);
        state_->stopping.store(true);
    }

    bool WorkerPool::accepting() const noexcept
    {
        return !state_->stopping.load();
    }

    bool WorkerPool::checkHealth()
    {
        if (!state_->stopping) {
            for (const auto& slot : state_->snapshot())
            {
                std::unique_lock lock(slot->mutex, std::try_to_lock);
                if (!lock || !slot->instance) continue;
                if (!slot->instance->alive() || !slot->instance->heartbeat()) state_->fault(*slot);
                if (state_->stopping) break;
            }
        }

        if (!state_->stopping) return true;

        // Retry locked slots on the next tick
        return !state_->stopAll();
    }

    WorkerStatus WorkerPool::erase(const std::string& name)
    {
        if (state_->stopping) return WorkerStatus::transportFailed;

        const auto slot = state_->getSlot(name);
        if (!slot) return WorkerStatus::notFound;

        std::lock_guard lock(slot->mutex);
        if (state_->stopping) return WorkerStatus::transportFailed;

        const bool removed = state_->registry.erase(name);

        // Explicit deletion is not a worker fault. Signal immediately and reap later.
        // Also discard a cached instance if its row was already removed externally.
        state_->retire(*slot);

        return removed ? WorkerStatus::completed : WorkerStatus::notFound;
    }

    WorkerStatus WorkerPool::configure(const std::string& name, const FunctionConfig& config)
    {
        if (state_->stopping) return WorkerStatus::transportFailed;

        const auto slot = state_->getSlot(name);
        if (!slot) return WorkerStatus::notFound;

        std::lock_guard lock(slot->mutex);
        if (state_->stopping) return WorkerStatus::transportFailed;
        if (!state_->registry.updateConfig(name, config)) return WorkerStatus::notFound;

        if (slot->instance) {
            try {
                slot->instance->group.apply(config.limits);
                slot->instance->ttl = config.ttl;
            } catch (const std::exception& error) {
                std::fprintf(stderr, "CAAS: configuration persisted, discarding instance: %s\n", error.what());
                state_->retire(*slot);
                return WorkerStatus::failed;
            }
        }

        return WorkerStatus::completed;
    }

    WorkerStatus WorkerPool::unload(const std::string& name)
    {
        if (state_->stopping) return WorkerStatus::transportFailed;

        const auto slot = state_->getSlot(name);
        if (!slot) return WorkerStatus::notFound;

        std::lock_guard lock(slot->mutex);
        if (state_->stopping) return WorkerStatus::transportFailed;
        if (!state_->registry.exists(name)) return WorkerStatus::notFound;

        state_->retire(*slot);

        return WorkerStatus::completed;
    }

    std::optional<FunctionRuntime> WorkerPool::runtime_snapshot(const std::string& name)
    {
        std::shared_ptr<State::Slot> slot;
        {
            std::lock_guard lock(state_->mutex);
            const auto it = state_->slots.find(name);
            if (it == state_->slots.end()) return FunctionRuntime{};
            slot = it->second;
        }

        std::unique_lock lock(slot->mutex, std::try_to_lock);
        if (!lock) return std::nullopt;

        const auto& instance = slot->instance;
        if (!instance) return FunctionRuntime{};

        // Observe without calling alive(), changing the instance, or taking a shared
        // reference to it (use_count is also used by the existing TTL eviction).
        return FunctionRuntime{
            instance->state == InstanceState::ready,
            instance->pid,
            instance.use_count() - 1,
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - instance->lastUsed).count(),
            read_cgroup_usage(instance->group.path())
        };
    }

    std::optional<CgroupUsage> WorkerPool::server_usage() const
    {
        return read_cgroup_usage(state_->cgroupRoot);
    }

    WorkerStatus WorkerPool::invoke(const std::string& name, const std::filesystem::path& directory, const std::function<bool()>& cancelled, const std::function<bool()>& authorized)
    {
        const auto interrupted = [&] { return state_->stopping || (cancelled && cancelled()); };
        if (interrupted()) return state_->stopping ? WorkerStatus::transportFailed : WorkerStatus::cancelled;

        const auto slot = state_->getSlot(name);
        if (!slot) return WorkerStatus::notFound;

        std::shared_ptr<Instance> instance;
        {
            std::lock_guard lock(slot->mutex);
            if (interrupted()) return state_->stopping ? WorkerStatus::transportFailed : WorkerStatus::cancelled;
            // Authorize this registration while holding the same slot lock used by deletion.
            if (authorized && !authorized()) return WorkerStatus::cancelled;

            auto& current = slot->instance;
            if (current && !current->alive()) state_->fault(*slot);
            if (state_->stopping) return WorkerStatus::transportFailed;
            if (current && current.use_count() == 1 && current->ttl >= 0 && Clock::now() - current->lastUsed >= std::chrono::seconds(current->ttl))
            {
                state_->retire(*slot);
            }

            if (!current) {
                // Read the current registration under the same lock used by deletion.
                const auto function = state_->registry.find(name);
                if (!function) return WorkerStatus::notFound;

                if (interrupted()) return state_->stopping ? WorkerStatus::transportFailed : WorkerStatus::cancelled;
#ifdef __linux__
                // Do not start a replacement until the old cgroup has been removed.
                const auto groupPath = state_->cgroupRoot / ("fn-" + name);
                const auto cleanupDeadline = Clock::now() + 1s;
                while (std::filesystem::exists(groupPath))
                {
                    if (interrupted()) return state_->stopping ? WorkerStatus::transportFailed : WorkerStatus::cancelled;
                    state_->reapRetired();
                    if (!std::filesystem::exists(groupPath)) break;
                    if (Clock::now() >= cleanupDeadline) return WorkerStatus::transportFailed;
                    std::this_thread::sleep_for(25ms);
                }
#endif
                current = std::make_shared<Instance>(*function, state_->executable, state_->cgroupRoot);
                const auto startup = current->ready(interrupted);
                if (startup != WorkerStatus::completed) {
                    if (startup == WorkerStatus::transportFailed) state_->fault(*slot);
                    else state_->retire(*slot);
                    return state_->stopping ? WorkerStatus::transportFailed : startup;
                }
            }

            instance = current;
        }

        const auto status = instance->invoke(directory, interrupted);
        {
            std::lock_guard lock(slot->mutex);
            if (slot->instance == instance && (status == WorkerStatus::transportFailed || !instance->alive())) {
                state_->fault(*slot);
            }
            instance->lastUsed = Clock::now();
            instance.reset();
        }

        return state_->stopping ? WorkerStatus::transportFailed : status;
    }

}
