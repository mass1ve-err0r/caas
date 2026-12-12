//
// Created by Ѕaadat Baig, 09.12.2026
//

#include "auth.h"
#include "worker_process.h"

#include <drogon/drogon.h>
#include <argon2.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <regex>
#include <semaphore>
#include <stdexcept>
#include <string_view>
#include <termios.h>
#include <unistd.h>


namespace CAAS::Authentication
{

    using namespace drogon;

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono_literals;

    namespace {

        constexpr auto cookieName = "CAAS_SESSION";
        constexpr auto sessionKey = "caas.admin";

        std::string random_token()
        {
            std::array<unsigned char, 32> bytes{};
            arc4random_buf(bytes.data(), bytes.size());

            return utils::binaryStringToHex(bytes.data(), bytes.size(), true);
        }

    }

    HttpResponsePtr response(HttpStatusCode code, const Json::Value& body)
    {
        auto result = HttpResponse::newHttpJsonResponse(body);
        result->setStatusCode(code);
        result->addHeader("Cache-Control", "no-store");

        return result;
    }

    HttpResponsePtr error(HttpStatusCode code, const std::string& message)
    {
        Json::Value body;
        body["error"] = message;

        return response(code, body);
    }

    HttpResponsePtr no_content()
    {
        auto result = HttpResponse::newHttpResponse();
        result->setStatusCode(k204NoContent);
        result->addHeader("Cache-Control", "no-store");

        return result;
    }

    bool valid_username(const std::string& value)
    {
        static const std::regex pattern("[A-Za-z0-9][A-Za-z0-9_.-]{0,63}");
        return std::regex_match(value, pattern);
    }

    bool valid_password(const std::string& value)
    {
        return value.size() >= 12 && value.size() <= 1024 && value.find('\0') == std::string::npos;
    }

    std::string hash_password(const std::string& password)
    {
        std::array<unsigned char, 16> salt{};
        arc4random_buf(salt.data(), salt.size());
        std::array<char, 256> encoded{};
        const auto status = argon2id_hash_encoded(2, 19456, 1, password.data(), password.size(), salt.data(), salt.size(), 32, encoded.data(), encoded.size());
        if (status != ARGON2_OK) throw std::runtime_error("Password hashing failed");

        return encoded.data();
    }

    namespace {

        HttpResponsePtr too_many()
        {
            auto result = error(k429TooManyRequests, "Too many authentication attempts; retry later");
            result->addHeader("Retry-After", "60");

            return result;
        }

        // Bound memory-hard password checks and throttle failures without accumulating
        // an unbounded map of clients.
        std::counting_semaphore<2> verificationSlots(2);
        std::mutex attemptsMutex;
        Clock::time_point windowStart = Clock::now();
        std::map<std::string, unsigned> failures;

        bool rate_limited(const std::string& peer, bool failed = false)
        {
            std::lock_guard lock(attemptsMutex);
            const auto now = Clock::now();
            if (now - windowStart >= 60s) {
                failures.clear();
                windowStart = now;
            }

            auto it = failures.find(peer);
            if (it == failures.end()) {
                if (failures.size() >= 4096) return true;
                if (!failed) return false;
                it = failures.emplace(peer, 0).first;
            }

            if (failed && it->second < 10) ++it->second;
            return it->second >= 10;
        }

        Credentials verify(const std::string& username, const std::string& password, const std::string& peer, FunctionRegistry& registry)
        {
            if (rate_limited(peer)) return {{}, true};
            if (!valid_username(username) || !valid_password(password)) {
                rate_limited(peer, true);
                return {};
            }

            if (!verificationSlots.try_acquire()) return {{}, true};

            struct Release
            {
                ~Release()
                {
                    verificationSlots.release();
                }
            } release;

            auto user = registry.user(username);
            static const auto dummy = hash_password(random_token());
            const auto& hash = user ? user->passwordHash : dummy;
            const auto status = argon2id_verify(hash.c_str(), password.data(), password.size());
            if (status != ARGON2_OK || !user) {
                rate_limited(peer, true);
                return {};
            }

            return {std::move(user), false};
        }

        std::string read_password(const char* prompt)
        {
            termios previous{};
            if (tcgetattr(STDIN_FILENO, &previous) != 0) throw std::runtime_error("A terminal is required");
            auto hidden = previous;
            hidden.c_lflag &= ~ECHO;
            std::cerr << prompt << std::flush;
            if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden) != 0) throw std::runtime_error("Cannot disable terminal echo");

            struct Restore
            {
                termios previous;
                ~Restore()
                {
                    tcsetattr(STDIN_FILENO, TCSANOW, &previous);
                    std::cerr << '\n';
                }
            } restore{previous};

            std::string password;
            if (!std::getline(std::cin, password)) throw std::runtime_error("Cannot read password");

            return password;
        }

    }

    Json::Value user_json(const User& user)
    {
        Json::Value result;
        result["id"] = static_cast<Json::Int64>(user.id);
        result["username"] = user.username;
        result["admin"] = user.admin;

        return result;
    }

    std::optional<AdminSession> authenticated(const HttpRequestPtr& request, FunctionRegistry& registry)
    {

        const auto session = request->session();
        if (!session) return std::nullopt;

        const auto data = session->getOptional<AdminSession>(sessionKey);
        if (!data || Clock::now() >= data->expires) return std::nullopt;
        // Drogon retains the old ID for ten seconds after rotation. Never authorize
        // it, including a request arriving before the login response is delivered.

        const auto& supplied = request->getCookie(cookieName);
        if (supplied.empty() || supplied == data->previousId || supplied != session->sessionId()) return std::nullopt;

        const auto user = registry.user(data->id);
        if (!user || !user->admin || user->passwordHash != data->passwordHash) return std::nullopt;

        return data;
    }

    HttpResponsePtr login(const HttpRequestPtr& request, FunctionRegistry& registry)
    {
        // Custom header plus JSON prevents a cross-origin HTML form login.
        if (request->getHeader("X-CAAS-Login") != "1") return error(k403Forbidden, "Missing login header");

        const auto body = request->getJsonObject();
        if (!body || !body->isObject() || !(*body)["username"].isString() || !(*body)["password"].isString()) {
            return error(k400BadRequest, "Expected username and password");
        }

        const auto peer = request->peerAddr().toIp();
        const auto credentials = verify((*body)["username"].asString(), (*body)["password"].asString(), peer, registry);
        if (credentials.rateLimited) return too_many();
        if (!credentials.user || !credentials.user->admin) {
            if (credentials.user) rate_limited(peer, true);
            return error(k401Unauthorized, "Invalid administrator credentials");
        }

        const auto session = request->session();
        if (!session) throw std::runtime_error("Sessions unavailable");

        const auto& user = *credentials.user;
        const auto csrf = random_token();

        session->clear();
        session->insert(sessionKey, AdminSession{user.id, user.passwordHash, csrf, session->sessionId(), Clock::now() + 8h});
        session->changeSessionIdToClient();

        Json::Value result;
        result["user"] = user_json(user);
        result["csrfToken"] = csrf;

        return response(k200OK, result);
    }

    std::optional<std::int64_t> parse_id(const std::string& text)
    {
        std::int64_t id = 0;
        const auto [end, status] = std::from_chars(text.data(), text.data() + text.size(), id);
        if (status != std::errc{} || end != text.data() + text.size() || id <= 0) return std::nullopt;

        return id;
    }

    // All management operations use the existing registry queue; no new threads.
    void dispatch(trantor::ConcurrentTaskQueue& queue, const HttpRequestPtr& request, DrogonCallback&& callback, FunctionRegistry& registry, WorkerPool& pool, std::mutex& mutationMutex, bool protectedRoute, bool mutation, std::function<HttpResponsePtr()> action)
    {
        queue.runTaskInQueue([request, callback = std::move(callback), &registry, &pool, &mutationMutex, protectedRoute, mutation, action = std::move(action)] {
            try {
                if (protectedRoute) {
                    if (auto denied = require_admin(request, registry)) {
                        callback(denied);
                        return;
                    }
                }
                if (mutation) {
                    std::lock_guard lock(mutationMutex);
                    if (!pool.accepting()) {
                        callback(error(k503ServiceUnavailable, "Server shutting down"));
                        return;
                    }
                    callback(action());
                } else {
                    callback(action());
                }
            } catch (const std::invalid_argument& exception) {
                callback(error(k400BadRequest, exception.what()));
            } catch (const std::exception& exception) {
                LOG_ERROR << exception.what();
                callback(error(k500InternalServerError, "Internal management error"));
            }
        });
    }

    HttpResponsePtr require_admin(const HttpRequestPtr& request, FunctionRegistry& registry)
    {
        const auto data = authenticated(request, registry);
        if (!data) return error(k401Unauthorized, "Administrator authentication required");
        if (request->method() != Get && request->method() != Head &&
            request->getHeader("X-CSRF-Token") != data->csrf)
        {
            return error(k403Forbidden, "Invalid CSRF token");
        }

        return nullptr;
    }

    Credentials authenticate_invocation(const HttpRequestPtr& request, FunctionRegistry& registry)
    {
        const auto& header = request->getHeader("Authorization");
        if (header.size() < 7 || header.size() > 1600 ||
            !std::equal(header.begin(), header.begin() + 6, "basic ", [](unsigned char a, char b) {
                return std::tolower(a) == b;
            })) return {};

        const auto encoded = std::string_view(header).substr(6);
        // Check ASCII before decoding, cannot trust anyone online, fuck all of you
        if (encoded.size() % 4 != 0 || encoded.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string_view::npos || !utils::isBase64(encoded)) return {};

        const auto decoded = utils::base64Decode(encoded);
        const auto separator = decoded.find(':');
        if (separator == std::string::npos) return {};

        return verify(decoded.substr(0, separator), decoded.substr(separator + 1), request->peerAddr().toIp(), registry);
    }

    HttpResponsePtr invocation_denied(const std::optional<InvocationAccess>& access, const Credentials& credentials)
    {
        if (!access) return error(k501NotImplemented, "Function not available");
        if (!access->maintenance_message.empty()) {
            Json::Value body;
            body["error"] = "Function under maintenance";
            body["message"] = access->maintenance_message;
            return response(k451UnavailableForLegalReasons, body);
        }
        if (!access->authEnabled) return nullptr;
        if (credentials.rateLimited) return too_many();
        if (!access->credentialsValid) {
            auto result = error(k401Unauthorized, "Function authentication required");
            result->addHeader("WWW-Authenticate", "Basic realm=\"CAAS\", charset=\"UTF-8\"");
            return result;
        }
        if (!access->assigned) return error(k403Forbidden, "User is not assigned to this function");

        return nullptr;
    }

    Json::Value access_json(const FunctionAccess& access)
    {
        Json::Value result;
        result["authEnabled"] = access.authEnabled;
        result["userIds"] = Json::Value(Json::arrayValue);
        for (auto id : access.userIds) result["userIds"].append(static_cast<Json::Int64>(id));

        return result;
    }

    std::vector<std::int64_t> parse_user_ids(const Json::Value& value)
    {
        if (!value.isArray()) throw std::invalid_argument("userIds must be an array of positive integer IDs");
        std::vector<std::int64_t> ids;
        for (const auto& id : value)
        {
            if (!id.isInt64() || id.asInt64() <= 0) throw std::invalid_argument("Invalid user ID");
            ids.push_back(id.asInt64());
        }

        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());

        return ids;
    }

    void configure_auth()
    {
        app().enableSession(1800, Cookie::SameSite::kStrict, cookieName, -1, random_token);
        app().setFileTypes({}).setImplicitPageEnable(false);

        app().registerSyncAdvice([](const HttpRequestPtr& request) -> HttpResponsePtr {
            if (request->method() == Options) return error(k403Forbidden, "CORS is disabled");
            const auto& path = request->path();
            auto prefix = path.substr(0, 11);
            std::transform(prefix.begin(), prefix.end(), prefix.begin(), [](unsigned char ch) { return std::tolower(ch); });
            if (prefix == "/functions" || (prefix == "/functions/" && !valid_name(path.substr(11)))) {
                return error(k501NotImplemented, "Invalid function endpoint");
            }

            return nullptr;
        });
    }

    int create_admin(const std::string& username)
    {
        try {
            if (!valid_username(username)) throw std::invalid_argument("Invalid username");
            const auto password = read_password("Password: ");
            if (!valid_password(password)) throw std::invalid_argument("Password must contain 12–1024 bytes");
            if (password != read_password("Confirm password: ")) throw std::invalid_argument("Passwords do not match");

            FunctionRegistry registry("functions.db");
            if (!registry.createUser(username, hash_password(password), true)) throw std::invalid_argument("User already exists");
            std::cout << "Administrator created: " << username << '\n';

            return 0;
        } catch (const std::exception& exception) {
            std::cerr << exception.what() << '\n';
            return 1;
        }
    }

}
