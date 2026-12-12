//
// Created by Saadat Baig, 09.12.2026
//

#pragma once

#include "worker_process.h"
#include <json/json.h>
#include <charconv>
#include <sstream>
#include <string_view>


namespace CAAS
{

    inline Json::Value metric_number(std::string_view text)
    {
        std::uint64_t number;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
        if (error == std::errc{} && end == text.data() + text.size()) return Json::Value(static_cast<Json::UInt64>(number));
        if (text == "max") return Json::Value("max");

        return Json::Value();
    }

    inline Json::Value cgroup_json(const std::optional<CgroupUsage>& usage)
    {
        if (!usage) return Json::Value();
        Json::Value result(Json::objectValue);
        result["path"] = usage->path.string();

        auto& files = result["files"] = Json::Value(Json::objectValue);

        for (const auto& [name, text] : usage->files)
        {
            if (name == "cpu.max") {
                std::istringstream input(text);
                std::string quota, period;
                if (input >> quota >> period) {
                    files[name]["quotaUsec"] = metric_number(quota);
                    files[name]["periodUsec"] = metric_number(period);
                }
            } else if (name == "cgroup.procs") {
                auto& pids = files[name] = Json::Value(Json::arrayValue);
                std::istringstream input(text);
                std::string pid;

                while (input >> pid) pids.append(metric_number(pid));
            } else if (name.ends_with(".events") || name == "cpu.stat") {
                auto& stats = files[name] = Json::Value(Json::objectValue);
                std::istringstream input(text);
                std::string key, value;

                while (input >> key >> value) stats[key] = metric_number(value);
            } else {
                files[name] = metric_number(text);
            }
        }

        return result;
    }

    inline Json::Value runtime_json(const std::optional<FunctionRuntime>& runtime)
    {
        if (!runtime) return Json::Value();
        Json::Value result;
        result["loaded"] = runtime->loaded;
        result["pid"] = runtime->pid > 0 ? Json::Value(static_cast<Json::Int64>(runtime->pid)) : Json::Value();
        result["activeInvocations"] = static_cast<Json::Int64>(runtime->active_invocations);
        result["idleMs"] = (runtime->loaded && runtime->active_invocations == 0) ? Json::Value(static_cast<Json::Int64>(runtime->idle_ms)) : Json::Value();
        result["cgroup"] = cgroup_json(runtime->cgroup);

        return result;
    }

}
