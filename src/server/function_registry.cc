//
// Created by Ѕaadаt Baig, 09.12.2026
//

#include "function_registry.h"

#include <sqlite3.h>
#include <memory>
#include <limits>
#include <stdexcept>


namespace CAAS
{
    namespace {

        using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

        void check(sqlite3* db, int result)
        {
            if (result != SQLITE_OK) {
                throw std::runtime_error(sqlite3_errmsg(db));
            }
        }

        Statement prepare(sqlite3* db, const char* sql)
        {
            sqlite3_stmt* statement = nullptr;
            check(db, sqlite3_prepare_v2(db, sql, -1, &statement, nullptr));

            return Statement(statement, sqlite3_finalize);
        }

        void bindText(sqlite3* db, sqlite3_stmt* statement, int index, const std::string& text)
        {
            check(db, sqlite3_bind_text(statement, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT));
        }

        void exec(sqlite3* db, const char* sql)
        {
            check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
        }

        void bindId(sqlite3* db, sqlite3_stmt* statement, int index, std::int64_t id)
        {
            check(db, sqlite3_bind_int64(statement, index, id));
        }

        void done(sqlite3* db, sqlite3_stmt* statement)
        {
            if (sqlite3_step(statement) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
        }

        void replaceUsers(sqlite3* db, const std::string& name, const std::vector<std::int64_t>& ids)
        {
            auto remove = prepare(db, "DELETE FROM function_users WHERE function_name = ?");
            bindText(db, remove.get(), 1, name);
            done(db, remove.get());

            for (const auto id : ids)
            {
                auto exists = prepare(db, "SELECT 1 FROM users WHERE id = ?");
                bindId(db, exists.get(), 1, id);

                const auto result = sqlite3_step(exists.get());
                if (result == SQLITE_DONE) throw std::invalid_argument("Unknown user ID");
                if (result != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(db));

                auto add = prepare(db, "INSERT INTO function_users (function_name, user_id) VALUES (?, ?) ON CONFLICT DO NOTHING");
                bindText(db, add.get(), 1, name);
                bindId(db, add.get(), 2, id);

                done(db, add.get());
            }
        }

        User readUser(sqlite3_stmt* statement)
        {
            return {
                sqlite3_column_int64(statement, 0),
                reinterpret_cast<const char*>(sqlite3_column_text(statement, 1)),
                reinterpret_cast<const char*>(sqlite3_column_text(statement, 2)),
                sqlite3_column_int(statement, 3) != 0
            };
        }

        std::optional<User> findUser(sqlite3* db, sqlite3_stmt* statement)
        {
            const auto result = sqlite3_step(statement);
            if (result == SQLITE_DONE) return std::nullopt;
            if (result != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(db));

            return readUser(statement);
        }

        void ensureColumn(sqlite3* db, const char* name, const char* sql)
        {
            {
                auto statement = prepare(db, "PRAGMA table_info(functions)");
                int result;
                while ((result = sqlite3_step(statement.get())) == SQLITE_ROW)
                {
                    if (std::string(reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1))) == name) return;
                }

                if (result != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
            }

            check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
        }

        int configInt(sqlite3_stmt* statement, int column, int minimum)
        {
            const auto value = sqlite3_column_int64(statement, column);
            if (sqlite3_column_type(statement, column) != SQLITE_INTEGER || value < minimum || value > std::numeric_limits<int>::max()) {
                throw std::runtime_error("Invalid function configuration in database");
            }

            return static_cast<int>(value);
        }

        FunctionConfig readConfig(sqlite3_stmt* statement, int offset)
        {
            return {
                configInt(statement, offset, -1),
                {configInt(statement, offset + 1, 1), configInt(statement, offset + 2, 1),
                 configInt(statement, offset + 3, 2)}
            };
        }

        void bindConfig(sqlite3* db, sqlite3_stmt* statement, int offset, const FunctionConfig& config)
        {
            check(db, sqlite3_bind_int(statement, offset, config.ttl));
            check(db, sqlite3_bind_int(statement, offset + 1, config.limits.memoryMaxMb));
            check(db, sqlite3_bind_int(statement, offset + 2, config.limits.cpuMaxPercent));
            check(db, sqlite3_bind_int(statement, offset + 3, config.limits.tasksMax));
        }

    }


    FunctionRegistry::FunctionRegistry(const std::filesystem::path& database)
    {
        const int result = sqlite3_open(database.c_str(), &database_);
        if (result != SQLITE_OK) {
            sqlite3_close(database_);
            throw std::runtime_error("Cannot open function database");
        }

        std::error_code permissionsError;
        std::filesystem::permissions(database, std::filesystem::perms::owner_read | std::filesystem::perms::owner_write,
                                     std::filesystem::perm_options::replace, permissionsError);
        if (permissionsError) {
            sqlite3_close(database_);
            throw std::runtime_error("Cannot restrict database permissions");
        }

        if (sqlite3_exec(database_, "PRAGMA foreign_keys = ON; PRAGMA busy_timeout = 5000;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            sqlite3_close(database_);
            throw std::runtime_error("Cannot enable database constraints");
        }

        if (sqlite3_exec(database_, R"(
        CREATE TABLE IF NOT EXISTS functions (
            name TEXT PRIMARY KEY NOT NULL,
            extension TEXT NOT NULL,
            manifest TEXT NOT NULL,
            binary BLOB NOT NULL,
            ttl INTEGER NOT NULL DEFAULT -1 CHECK(ttl >= -1),
            memory_max_mb INTEGER NOT NULL DEFAULT 128 CHECK(memory_max_mb >= 1),
            cpu_max_percent INTEGER NOT NULL DEFAULT 200 CHECK(cpu_max_percent >= 1),
            tasks_max INTEGER NOT NULL DEFAULT 17 CHECK(tasks_max >= 2)
        );
        CREATE TABLE IF NOT EXISTS server_settings (
            id INTEGER PRIMARY KEY CHECK(id = 1),
            http_threads INTEGER NOT NULL DEFAULT 2 CHECK(http_threads > 0),
            execution_threads INTEGER NOT NULL DEFAULT 32 CHECK(execution_threads > 0)
        );
        INSERT INTO server_settings (id) VALUES (1) ON CONFLICT(id) DO NOTHING;
    )", nullptr, nullptr, nullptr) != SQLITE_OK) {
            sqlite3_close(database_);
            throw std::runtime_error("Cannot initialize function database");
        }

        try {
            check(database_, sqlite3_exec(database_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
            ensureColumn(database_, "memory_max_mb", "ALTER TABLE functions ADD COLUMN memory_max_mb INTEGER NOT NULL DEFAULT 128 CHECK(memory_max_mb >= 1)");
            ensureColumn(database_, "cpu_max_percent", "ALTER TABLE functions ADD COLUMN cpu_max_percent INTEGER NOT NULL DEFAULT 200 CHECK(cpu_max_percent >= 1)");
            ensureColumn(database_, "tasks_max", "ALTER TABLE functions ADD COLUMN tasks_max INTEGER NOT NULL DEFAULT 17 CHECK(tasks_max >= 2)");
            ensureColumn(database_, "auth_enabled", "ALTER TABLE functions ADD COLUMN auth_enabled INTEGER NOT NULL DEFAULT 0 CHECK(auth_enabled IN (0, 1))");
            ensureColumn(database_, "maintenance_message", "ALTER TABLE functions ADD COLUMN maintenance_message TEXT NOT NULL DEFAULT ''");

            exec(database_, R"(
            CREATE TABLE IF NOT EXISTS users (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                username TEXT UNIQUE NOT NULL,
                password_hash TEXT NOT NULL,
                is_admin INTEGER NOT NULL CHECK(is_admin IN (0, 1))
            );
            CREATE TABLE IF NOT EXISTS function_users (
                function_name TEXT NOT NULL REFERENCES functions(name) ON DELETE CASCADE,
                user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
                PRIMARY KEY (function_name, user_id)
            );
            CREATE INDEX IF NOT EXISTS function_users_user_id ON function_users(user_id);
        )");
            check(database_, sqlite3_exec(database_, "COMMIT", nullptr, nullptr, nullptr));
        } catch (...) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
            sqlite3_close(database_);
            throw;
        }
    }

    FunctionRegistry::~FunctionRegistry()
    {
        sqlite3_close(database_);
    }

    ServerSettings FunctionRegistry::settings()
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT http_threads, execution_threads FROM server_settings WHERE id = 1");
        if (sqlite3_step(statement.get()) != SQLITE_ROW) {
            throw std::runtime_error("Cannot read server settings");
        }

        const auto http = sqlite3_column_int64(statement.get(), 0);
        const auto execution = sqlite3_column_int64(statement.get(), 1);
        if (sqlite3_column_type(statement.get(), 0) != SQLITE_INTEGER ||
            sqlite3_column_type(statement.get(), 1) != SQLITE_INTEGER ||
            http < 1 || execution < 1 ||
            http > std::numeric_limits<int>::max() || execution > std::numeric_limits<int>::max())
        {
            throw std::runtime_error("Invalid server thread counts");
        }

        return {static_cast<int>(http), static_cast<int>(execution)};
    }

    void FunctionRegistry::update_settings(const ServerSettings& settings)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "UPDATE server_settings SET http_threads = ?, execution_threads = ? WHERE id = 1");
        check(database_, sqlite3_bind_int(statement.get(), 1, settings.httpThreads));
        check(database_, sqlite3_bind_int(statement.get(), 2, settings.executionThreads));

        done(database_, statement.get());
    }

    std::vector<FunctionMetadata> FunctionRegistry::metadata(const std::optional<std::string>& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, name ?
            "SELECT name, extension, manifest, length(binary), ttl, memory_max_mb, cpu_max_percent, tasks_max, auth_enabled, maintenance_message FROM functions WHERE name = ?" :
            "SELECT name, extension, '', length(binary), ttl, memory_max_mb, cpu_max_percent, tasks_max, auth_enabled, maintenance_message FROM functions ORDER BY name");
        if (name) bindText(database_, statement.get(), 1, *name);

        std::vector<FunctionMetadata> result;
        int status;
        while ((status = sqlite3_step(statement.get())) == SQLITE_ROW)
        {
            result.push_back({
                reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 0)),
                reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1)),
                reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 2)),
                sqlite3_column_int64(statement.get(), 3), readConfig(statement.get(), 4),
                sqlite3_column_int(statement.get(), 8) != 0,
                reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 9))
            });
        }
        if (status != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_));

        return result;
    }

    bool FunctionRegistry::set_maintenance(const std::string& name, const std::string& message)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "UPDATE functions SET maintenance_message = ? WHERE name = ?");
        bindText(database_, statement.get(), 1, message);
        bindText(database_, statement.get(), 2, name);
        done(database_, statement.get());

        return sqlite3_changes(database_) == 1;
    }

    bool FunctionRegistry::insert(const Function& function, const FunctionAccess& access)
    {
        std::lock_guard lock(mutex_);
        exec(database_, "BEGIN IMMEDIATE");
        try {
            auto statement = prepare(database_, "INSERT INTO functions (name, extension, manifest, binary, ttl, memory_max_mb, cpu_max_percent, tasks_max, auth_enabled) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(name) DO NOTHING");
            bindText(database_, statement.get(), 1, function.name);
            bindText(database_, statement.get(), 2, function.extension);
            bindText(database_, statement.get(), 3, function.manifest);
            check(database_, sqlite3_bind_blob(statement.get(), 4, function.binary.data(), static_cast<int>(function.binary.size()), SQLITE_TRANSIENT));
            bindConfig(database_, statement.get(), 5, {function.ttl, function.limits});
            check(database_, sqlite3_bind_int(statement.get(), 9, access.authEnabled));
            done(database_, statement.get());

            const bool inserted = sqlite3_changes(database_) == 1;
            if (inserted) replaceUsers(database_, function.name, access.userIds);

            exec(database_, "COMMIT");

            return inserted;
        } catch (...) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    bool FunctionRegistry::exists(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT 1 FROM functions WHERE name = ?");
        bindText(database_, statement.get(), 1, name);

        const int result = sqlite3_step(statement.get());
        if (result != SQLITE_ROW && result != SQLITE_DONE) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }

        return result == SQLITE_ROW;
    }

    bool FunctionRegistry::erase(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "DELETE FROM functions WHERE name = ?");
        bindText(database_, statement.get(), 1, name);
        if (sqlite3_step(statement.get()) != SQLITE_DONE) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }

        return sqlite3_changes(database_) == 1;
    }

    std::optional<FunctionConfig> FunctionRegistry::config(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT ttl, memory_max_mb, cpu_max_percent, tasks_max FROM functions WHERE name = ?");
        bindText(database_, statement.get(), 1, name);

        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) return std::nullopt;
        if (result != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(database_));

        return readConfig(statement.get(), 0);
    }

    bool FunctionRegistry::updateConfig(const std::string& name, const FunctionConfig& config)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "UPDATE functions SET ttl = ?, memory_max_mb = ?, cpu_max_percent = ?, tasks_max = ? WHERE name = ?");
        bindConfig(database_, statement.get(), 1, config);
        bindText(database_, statement.get(), 5, name);

        if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_));

        return sqlite3_changes(database_) == 1;
    }

    std::optional<Function> FunctionRegistry::find(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT extension, manifest, binary, ttl, memory_max_mb, cpu_max_percent, tasks_max FROM functions WHERE name = ?");
        bindText(database_, statement.get(), 1, name);

        const int result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) {
            return std::nullopt;
        }
        if (result != SQLITE_ROW) {
            throw std::runtime_error(sqlite3_errmsg(database_));
        }

        const auto* binary = static_cast<const char*>(sqlite3_column_blob(statement.get(), 2));
        const auto length = sqlite3_column_bytes(statement.get(), 2);
        const auto config = readConfig(statement.get(), 3);

        return Function {
            name,
            reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 0)),
            reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 1)),
            length ? std::string(binary, length) : std::string{},
            config.ttl,
            config.limits
        };
    }

    std::optional<User> FunctionRegistry::user(const std::string& username)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT id, username, password_hash, is_admin FROM users WHERE username = ?");
        bindText(database_, statement.get(), 1, username);

        return findUser(database_, statement.get());
    }

    std::optional<User> FunctionRegistry::user(std::int64_t id)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT id, username, password_hash, is_admin FROM users WHERE id = ?");
        bindId(database_, statement.get(), 1, id);

        return findUser(database_, statement.get());
    }

    std::vector<User> FunctionRegistry::users() {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT id, username, '', is_admin FROM users ORDER BY id");

        std::vector<User> result;
        int status;
        while ((status = sqlite3_step(statement.get())) == SQLITE_ROW) result.push_back(readUser(statement.get()));
        if (status != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_));

        return result;
    }

    bool FunctionRegistry::createUser(const std::string& username, const std::string& hash, bool admin)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "INSERT INTO users (username, password_hash, is_admin) VALUES (?, ?, ?) ON CONFLICT(username) DO NOTHING");
        bindText(database_, statement.get(), 1, username);
        bindText(database_, statement.get(), 2, hash);
        check(database_, sqlite3_bind_int(statement.get(), 3, admin));

        done(database_, statement.get());

        return sqlite3_changes(database_) == 1;
    }

    bool FunctionRegistry::deleteUser(std::int64_t id)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "DELETE FROM users WHERE id = ? AND (is_admin = 0 OR (SELECT COUNT(*) FROM users WHERE is_admin = 1) > 1)");
        bindId(database_, statement.get(), 1, id);

        done(database_, statement.get());

        return sqlite3_changes(database_) == 1;
    }

    bool FunctionRegistry::changePassword(std::int64_t id, const std::string& hash)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "UPDATE users SET password_hash = ? WHERE id = ?");
        bindText(database_, statement.get(), 1, hash);
        bindId(database_, statement.get(), 2, id);

        done(database_, statement.get());

        return sqlite3_changes(database_) == 1;
    }

    std::optional<FunctionAccess> FunctionRegistry::access(const std::string& name)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, "SELECT f.auth_enabled, a.user_id FROM functions f LEFT JOIN function_users a ON a.function_name = f.name WHERE f.name = ? ORDER BY a.user_id");
        bindText(database_, statement.get(), 1, name);

        FunctionAccess access;

        int status = sqlite3_step(statement.get());
        if (status == SQLITE_DONE) return std::nullopt;
        if (status != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(database_));

        access.authEnabled = sqlite3_column_int(statement.get(), 0) != 0;

        do {
            if (sqlite3_column_type(statement.get(), 1) != SQLITE_NULL) access.userIds.push_back(sqlite3_column_int64(statement.get(), 1));
        } while ((status = sqlite3_step(statement.get())) == SQLITE_ROW);

        if (status != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_));

        return access;
    }

    bool FunctionRegistry::updateAccess(const std::string& name, const FunctionAccess& access) {
        std::lock_guard lock(mutex_);

        exec(database_, "BEGIN IMMEDIATE");
        try {
            auto statement = prepare(database_, "UPDATE functions SET auth_enabled = ? WHERE name = ?");
            check(database_, sqlite3_bind_int(statement.get(), 1, access.authEnabled));
            bindText(database_, statement.get(), 2, name);
            done(database_, statement.get());

            const bool updated = sqlite3_changes(database_) == 1;
            if (updated) replaceUsers(database_, name, access.userIds);

            exec(database_, "COMMIT");

            return updated;
        } catch (...) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
            throw;
        }
    }

    std::optional<InvocationAccess> FunctionRegistry::invocationAccess(const std::string& name, const std::optional<User>& user)
    {
        std::lock_guard lock(mutex_);
        auto statement = prepare(database_, R"(
        SELECT f.auth_enabled, u.id IS NOT NULL, a.user_id IS NOT NULL, f.maintenance_message
        FROM functions f
        LEFT JOIN users u ON u.id = ? AND u.password_hash = ?
        LEFT JOIN function_users a ON a.function_name = f.name AND a.user_id = u.id
        WHERE f.name = ?
    )");
        bindId(database_, statement.get(), 1, user ? user->id : 0);
        bindText(database_, statement.get(), 2, user ? user->passwordHash : "");
        bindText(database_, statement.get(), 3, name);

        const auto result = sqlite3_step(statement.get());
        if (result == SQLITE_DONE) return std::nullopt;
        if (result != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(database_));

        return InvocationAccess{
            sqlite3_column_int(statement.get(), 0) != 0,
            sqlite3_column_int(statement.get(), 1) != 0,
            sqlite3_column_int(statement.get(), 2) != 0,
            reinterpret_cast<const char*>(sqlite3_column_text(statement.get(), 3))
        };
    }

}
