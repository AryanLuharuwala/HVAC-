// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: WORKFLOWS — Workflow definitions, instances, advancement
// Compile flag: -DMODULE_WORKFLOWS
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_WORKFLOWS

#include "core.h"

#ifdef MODULE_AUTOMATION
#include "module_automation.h"
#endif

// ════════════════════════════════════════════════════════════════════════════════
// Workflow advancement (needs Lua for condition evaluation)
// ════════════════════════════════════════════════════════════════════════════════

inline void advanceWorkflows(WorldGraph& wg) {
    for (auto& [wid, wi] : wg.workflow_instances) {
        if (wi.status != "running") continue;
        auto dit = wg.workflow_defs.find(wi.def_id);
        if (dit == wg.workflow_defs.end()) continue;
        auto* step = dit->second.findStep(wi.current_step_id);
        if (!step) continue;
        for (auto& tr : step->transitions) {
            bool should_transition = false;
            if (tr.condition.empty()) {
                should_transition = true;
            } else {
#ifdef MODULE_AUTOMATION
                if (wg.rule_engine) {
                    std::string lua_code = "state = {}\n";
                    if (wi.state.is_object()) {
                        for (auto& [k, v] : wi.state.items()) {
                            if (v.is_number()) lua_code += "state." + k + " = " + std::to_string(v.get<double>()) + "\n";
                            else if (v.is_boolean()) lua_code += "state." + k + " = " + (v.get<bool>() ? "true" : "false") + "\n";
                            else if (v.is_string()) lua_code += "state." + k + " = \"" + v.get<std::string>() + "\"\n";
                        }
                    }
                    lua_code += "return " + tr.condition;
                    lua_State* L = wg.rule_engine->lua.getState();
                    if (L && luaL_dostring(L, lua_code.c_str()) == LUA_OK) {
                        should_transition = lua_toboolean(L, -1);
                        lua_pop(L, 1);
                    } else if (L) { lua_pop(L, 1); }
                }
#endif
            }
            if (should_transition) {
#ifdef MODULE_AUTOMATION
                if (wg.rule_engine && !step->exit_script.empty()) {
                    luaL_dostring(wg.rule_engine->lua.getState(), step->exit_script.c_str());
                    lua_settop(wg.rule_engine->lua.getState(), 0);
                }
#endif
                wi.current_step_id = tr.target_step_id;
                wi.updated_at = now_ms();
                if (wi.current_step_id == dit->second.terminal_step_id) wi.status = "completed";
#ifdef MODULE_AUTOMATION
                auto* newStep = dit->second.findStep(wi.current_step_id);
                if (wg.rule_engine && newStep && !newStep->entry_script.empty()) {
                    luaL_dostring(wg.rule_engine->lua.getState(), newStep->entry_script.c_str());
                    lua_settop(wg.rule_engine->lua.getState(), 0);
                }
#endif
                wg.emitEvent("workflow_transition", wid,
                    Value::jsonVal(json({{"from",step->id},{"to",tr.target_step_id},{"workflow",wid}})));
                wg.redis.set("workflow_inst:" + wi.id, wi.toJson().dump());
                break;
            }
        }
    }
}

// ════════════════════════════════════════════════════════════════════════════════
// Routes
// ════════════════════════════════════════════════════════════════════════════════

inline void workflows_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/workflows")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json j = json::object();
        json defs = json::array();
        for (auto& [id, wd] : wg.workflow_defs) defs.push_back(wd.toJson());
        j["definitions"] = defs;
        json insts = json::array();
        for (auto& [id, wi] : wg.workflow_instances) insts.push_back(wi.toJson());
        j["instances"] = insts;
        return crow::response(200, j.dump());
    });

    CROW_ROUTE(app, "/workflows").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto wd = WorkflowDef::fromJson(j);
            if (wd.id.empty()) wd.id = "wf-" + std::to_string(now_ms());
            wg.workflow_defs[wd.id] = wd;
            return crow::response(200, wd.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/workflow/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto wd = WorkflowDef::fromJson(j);
            wd.id = id;
            wg.workflow_defs[id] = wd;
            return crow::response(200, wd.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/workflow/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = wg.workflow_defs.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/workflow/<str>/start").methods("POST"_method)([&wg](const crow::request& req, const std::string& def_id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_defs.find(def_id);
        if (it == wg.workflow_defs.end()) return crow::response(404, R"({"error":"workflow def not found"})");
        auto& def = it->second;
        WorkflowInstance inst;
        inst.id = "wi-" + std::to_string(now_ms());
        inst.def_id = def_id;
        inst.current_step_id = def.initial_step_id;
        inst.status = "running";
        inst.started_at = now_ms();
        try { auto b = json::parse(req.body); if (b.contains("contract_id")) inst.contract_id = b["contract_id"]; } catch (...) {}
        wg.workflow_instances[inst.id] = inst;
        return crow::response(200, inst.toJson().dump());
    });

    CROW_ROUTE(app, "/workflow/instance/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_instances.find(id);
        if (it == wg.workflow_instances.end()) return crow::response(404, R"({"error":"instance not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/workflow/instance/<str>/advance").methods("POST"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_instances.find(id);
        if (it == wg.workflow_instances.end()) return crow::response(404, R"({"error":"instance not found"})");
        try {
            auto b = json::parse(req.body);
            if (b.contains("step")) it->second.current_step_id = b["step"];
            if (b.contains("status")) it->second.status = b["status"];
            if (b.contains("state")) it->second.state = b["state"];
            it->second.updated_at = now_ms();
        } catch (...) { return crow::response(400, R"({"error":"bad json"})"); }
        return crow::response(200, it->second.toJson().dump());
    });
}

inline void seedWorkflowsDemo(WorldGraph& wg) {
    {
        WorkflowDef wf;
        wf.id = "wf-comfort-recovery";
        wf.label = "Comfort Recovery";
        wf.initial_step_id = "assess";
        wf.terminal_step_id = "resolved";
        wf.steps = {
            {"assess", "Assessing Deviation", "", "",
                {{"temp_deviation > 5", "emergency", ""}, {"temp_deviation <= 5", "adjust", ""}}},
            {"emergency", "Emergency Override", "", "",
                {{"temp_within_range", "monitoring", ""}}},
            {"adjust", "Adjusting Setpoints", "", "",
                {{"temp_within_range", "monitoring", ""}}},
            {"monitoring", "Monitoring Recovery", "", "",
                {{"comfort_score > 80", "resolved", ""}, {"timeout_15min", "escalate", ""}}},
            {"escalate", "Escalated", "", "",
                {{"manual_resolve", "resolved", ""}}},
            {"resolved", "Resolved", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }
    {
        WorkflowDef wf;
        wf.id = "wf-filter-maintenance";
        wf.label = "Filter Maintenance";
        wf.initial_step_id = "detected";
        wf.terminal_step_id = "completed";
        wf.steps = {
            {"detected", "Filter Dirty Detected", "", "",
                {{"acknowledged", "scheduled", ""}}},
            {"scheduled", "Maintenance Scheduled", "", "",
                {{"work_started", "in_progress", ""}}},
            {"in_progress", "Replacing Filter", "", "",
                {{"filter_replaced", "verification", ""}}},
            {"verification", "Verifying Airflow", "", "",
                {{"airflow_normal", "completed", ""}}},
            {"completed", "Completed", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }
}

inline void initWorkflowsModule() {
    registerModule({
        "workflows", "Workflows",
        nullptr, seedWorkflowsDemo,
        workflows_register_routes,
        nullptr,
        "page-workflows", "Workflows", "workflow"
    });
}

#endif // MODULE_WORKFLOWS
