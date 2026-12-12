//
// Created by Ѕaadat Baig, 09.12.2026
//

#include "marshaller.h"
#include "fork_server.h"
#include "../common/ipc.h"
#include "../common/cgroup.h"
#include "../common/native_module.h"

#include <libcob.h>
#include <json/json.h>

#include <cstdlib>
#include <charconv>
#include <string_view>
#include <cstdio>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <stdexcept>
#include <vector>
#include <utility>


namespace
{
    namespace fs = std::filesystem;

    class ModuleRejected : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    struct Parameter
    {
        std::string name;
        std::string direction;
        CAAS::Picture picture;
        std::string buffer;
    };

    Json::Value readJson(const fs::path& path)
    {
        std::ifstream stream(path);
        Json::CharReaderBuilder reader;
        reader["failIfExtra"] = true;
        reader["rejectDupKeys"] = true;
        Json::Value value;
        if (!Json::parseFromStream(reader, stream, &value, nullptr) || !value.isObject()) {
            throw std::invalid_argument("Expected a JSON object in " + path.filename().string());
        }

        return value;
    }

    std::string requiredString(const Json::Value& object, const char* key)
    {
        if (!object.isObject() || !object[key].isString() || object[key].asString().empty()) {
            throw std::invalid_argument(std::string("Missing or invalid field: ") + key);
        }

        return object[key].asString();
    }

    std::vector<Parameter> parameters(const Json::Value& manifest, const Json::Value& input)
    {
        const auto& definitions = manifest["parameters"];
        if (!definitions.isArray() || definitions.size() > 16) {
            throw std::invalid_argument("parameters must be an array of at most 16 entries");
        }

        std::set<std::string> names;
        std::set<std::string> inputs;
        std::vector<Parameter> result;
        result.reserve(definitions.size());
        for (const auto& definition : definitions)
        {
            auto name = requiredString(definition, "name");
            auto direction = requiredString(definition, "direction");
            if (!names.insert(name).second || (direction != "in" && direction != "out" && direction != "inout")) {
                throw std::invalid_argument("Duplicate parameter name or invalid direction");
            }

            if (requiredString(definition, "usage") != "DISPLAY") {
                throw std::invalid_argument("Only DISPLAY parameters are supported");
            }

            auto picture = CAAS::parsePicture(requiredString(definition, "picture"));
            auto buffer = picture.empty();
            if (direction != "out") {
                if (!input[name].isString()) {
                    throw std::invalid_argument("Expected string input: " + name);
                }
                inputs.insert(name);
                buffer = picture.encode(input[name].asString());
            }

            result.push_back({std::move(name), std::move(direction), picture, std::move(buffer)});
        }

        for (const auto& name : input.getMemberNames())
        {
            if (!inputs.contains(name)) {
                throw std::invalid_argument("Unexpected input: " + name);
            }
        }

        return result;
    }

    void* preload(const fs::path& directory, const std::string& entry)
    {
        // GnuCOBOL 3.2 tries the exact preload path if its normal search fails.
        const auto library = directory / (std::string("module") + CAAS::moduleExtension);
        if (setenv("COB_PRE_LOAD", library.c_str(), 1) != 0 || setenv("COB_LIBRARY_PATH", directory.c_str(), 1) != 0 || unsetenv("COB_LOAD_CASE") != 0) {
            throw std::runtime_error("Cannot configure GnuCOBOL runtime");
        }

        // leggo
        cob_init(0, nullptr);

        // Check that the selected symbol belongs to the supplied library rather than
        // silently invoking an unrelated symbol resolved by the runtime.
        void* handle = dlopen(library.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            throw ModuleRejected("Cannot load module: incompatible or missing dependencies");
        }

        void* symbol = cob_resolve(entry.c_str());
        Dl_info info{};
        std::error_code pathError;
        if (!symbol || dladdr(symbol, &info) == 0 || !info.dli_fname || !fs::equivalent(library, info.dli_fname, pathError)) {
            throw ModuleRejected("Entrypoint not resolved from the uploaded module");
        }

        return handle;
    }

    Json::Value execute(const fs::path& directory, const Json::Value& manifest, const std::string& entry)
    {
        const auto input = readJson(directory / "input.json");
        auto values = parameters(manifest, input);
        std::vector<void*> arguments;
        arguments.reserve(values.size());
        for (auto& value : values)
        {
            arguments.push_back(value.buffer.data());
        }

        const int returnCode = cob_call(entry.c_str(), static_cast<int>(arguments.size()), arguments.data());

        Json::Value outputs(Json::objectValue);
        for (const auto& value : values)
        {
            if (value.direction != "in") {
                outputs[value.name] = value.picture.decode(value.buffer);
            }
        }

        Json::Value result;
        result["returnCode"] = returnCode;
        result["result"] = std::move(outputs);

        return result;
    }

    int invoke(const fs::path& directory, const Json::Value& manifest, const std::string& entry)
    {
        Json::Value envelope;
        try {
            envelope["body"] = execute(directory, manifest, entry);
            envelope["status"] = 200;
        } catch (const std::invalid_argument& error) {
            envelope["status"] = 400;
            envelope["body"]["error"] = error.what();
        } catch (const std::exception& error) {
            envelope["status"] = 422;
            envelope["body"]["error"] = error.what();
        }

        std::ofstream output(directory / "result.json");
        output << envelope;
        output.close();

        return output ? 0 : 1;
    }

}


int main(int argc, char** argv)
{
    if (argc != 4) {
        return 1;
    }

    pid_t host = 0;
    const std::string_view hostText = argv[2];
    const auto [end, error] = std::from_chars(hostText.data(), hostText.data() + hostText.size(), host);
    if (error != std::errc{} || end != hostText.data() + hostText.size()) return 1;

    CAAS::armHostDeath(host);

    const fs::path directory = argv[1];
    Json::Value manifest;
    std::string entry;
    void* handle = nullptr;

    try {
        // Join the limited cgroup before any uploaded code or libcob is initialized.
        CAAS::joinCgroup(argv[3]);
        manifest = readJson(directory / "manifest.json");
        entry = requiredString(manifest, "entrypoint");
        if (!std::regex_match(entry, std::regex("[A-Za-z](?:[A-Za-z0-9_-]{0,61}[A-Za-z0-9])?"))) {
            throw std::invalid_argument("Invalid entrypoint");
        }

        handle = preload(directory, entry);
    } catch (const std::invalid_argument& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return CAAS::IPC::startupRejected;
    } catch (const ModuleRejected& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return CAAS::IPC::startupRejected;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }

    try {
        const int status = CAAS::serveForks(directory, host, [&](const fs::path& request) {
            return invoke(request, manifest, entry);
        });

        cob_tidy();
        dlclose(handle);

        return status;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }

}
