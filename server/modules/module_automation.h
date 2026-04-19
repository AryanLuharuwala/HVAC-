// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: AUTOMATION — Lua-powered rule engine
// Compile flag: -DMODULE_AUTOMATION
// Requires: liblua
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_AUTOMATION

#include "core.h"

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

// ════════════════════════════════════════════════════════════════════════════════
// AutomationRule
// ════════════════════════════════════════════════════════════════════════════════

struct AutomationRule {
    std::string id;
    std::string name;
    std::string description;
    bool enabled = true;

    struct Trigger {
        std::string type;       // "property_change", "threshold", "periodic", "event"
        std::string schema_id;
        std::string property;
        std::string event_name;
        json toJson() const { return {{"type",type},{"schema_id",schema_id},{"property",property},{"event_name",event_name}}; }
        static Trigger fromJson(const json& j) {
            return {j.value("type","property_change"),j.value("schema_id",""),j.value("property","*"),j.value("event_name","")};
        }
    } trigger;

    std::string condition;
    std::string script;
    std::string category;
    uint64_t last_fired_ms = 0;
    uint64_t fire_count = 0;
    uint64_t cooldown_ms = 0;

    struct FiringRecord {
        uint64_t timestamp;
        std::string entity_id;
        std::string entity_label;
        std::vector<std::string> actions_taken;
    };
    std::deque<FiringRecord> history;

    json toJson() const {
        json j={{"id",id},{"name",name},{"description",description},{"enabled",enabled},
                {"trigger",trigger.toJson()},{"condition",condition},{"script",script},
                {"category",category},{"last_fired_ms",last_fired_ms},
                {"fire_count",fire_count},{"cooldown_ms",cooldown_ms}};
        j["history"]=json::array();
        for(auto& h:history){
            j["history"].push_back({{"timestamp",h.timestamp},{"entity_id",h.entity_id},
                {"entity_label",h.entity_label},{"actions",h.actions_taken}});
        }
        return j;
    }

    static AutomationRule fromJson(const json& j) {
        AutomationRule r;
        r.id=j.value("id",""); r.name=j.value("name",""); r.description=j.value("description","");
        r.enabled=j.value("enabled",true); r.category=j.value("category","");
        r.condition=j.value("condition",""); r.script=j.value("script","");
        r.cooldown_ms=j.value("cooldown_ms",(uint64_t)0);
        if(j.contains("trigger")) r.trigger=Trigger::fromJson(j["trigger"]);
        return r;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// LuaEngine
// ════════════════════════════════════════════════════════════════════════════════

class LuaEngine {
    lua_State* L = nullptr;
    bool available_ = false;

public:
    struct ScriptResult {
        bool success = false;
        std::string error;
        struct PropSet { std::string entity_id, key; Value value; };
        std::vector<PropSet> property_sets;
        struct EventEmit { std::string name, entity_id, payload; };
        std::vector<EventEmit> events;
    };

    LuaEngine() {
        L = luaL_newstate();
        if (L) {
            luaL_openlibs(L);
            available_ = true;
        }
    }
    ~LuaEngine() { if (L) lua_close(L); }

    bool isAvailable() const { return available_; }
    lua_State* getState() const { return L; }

    static std::string buildEntityEnv(const Entity& entity) {
        std::string s = "entity = { id = \"" + entity.id + "\", schema = \"" + entity.schema_id
                      + "\", parent_id = \"" + entity.parent_id + "\", props = {} }\n";
        for (auto& [k, v] : entity.properties) {
            if (v.type == ValueType::NUMBER)
                s += "entity.props." + k + " = " + std::to_string(v.num_val) + "\n";
            else if (v.type == ValueType::BOOL)
                s += "entity.props." + k + " = " + (v.bool_val ? "true" : "false") + "\n";
            else if (v.type == ValueType::STRING) {
                std::string escaped = v.str_val;
                size_t pos = 0;
                while ((pos = escaped.find('"', pos)) != std::string::npos) {
                    escaped.replace(pos, 1, "\\\""); pos += 2;
                }
                s += "entity.props." + k + " = \"" + escaped + "\"\n";
            }
        }
        return s;
    }

    bool evaluateCondition(const std::string& expr, const Entity& entity) {
        if (!available_ || expr.empty()) return true;
        std::string code = buildEntityEnv(entity) + "return " + expr;
        if (luaL_dostring(L, code.c_str()) == LUA_OK) {
            bool result = lua_toboolean(L, -1);
            lua_pop(L, 1);
            return result;
        }
        lua_pop(L, 1);
        return false;
    }

    ScriptResult executeScript(const std::string& script, const Entity& entity, void* wg_ptr);

private:
    static void registerCallbacks(lua_State* L);
};

// ════════════════════════════════════════════════════════════════════════════════
// SSH Exec Log (used by automation scripts)
// ════════════════════════════════════════════════════════════════════════════════

struct SshExecRecord {
    uint64_t timestamp;
    std::string host, user, command;
    int exit_code;
    std::string output;
    std::string triggered_by;
};
inline std::mutex& getSshLogMtx() { static std::mutex m; return m; }
inline std::deque<SshExecRecord>& getSshLog() { static std::deque<SshExecRecord> log; return log; }
static const size_t SSH_LOG_MAX = 100;

// ════════════════════════════════════════════════════════════════════════════════
// Lua C Callbacks
// ════════════════════════════════════════════════════════════════════════════════

static int lua_cb_set_property(lua_State* LS) {
    lua_getglobal(LS, "_result_ptr");
    auto* res = static_cast<LuaEngine::ScriptResult*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    LuaEngine::ScriptResult::PropSet ps;
    ps.entity_id = luaL_checkstring(LS, 1);
    ps.key = luaL_checkstring(LS, 2);
    if (lua_isnumber(LS, 3)) ps.value = Value::number(lua_tonumber(LS, 3));
    else if (lua_isboolean(LS, 3)) ps.value = Value::boolean(lua_toboolean(LS, 3));
    else if (lua_isstring(LS, 3)) ps.value = Value::string(lua_tostring(LS, 3));
    res->property_sets.push_back(ps);
    return 0;
}

static int lua_cb_emit_event(lua_State* LS) {
    lua_getglobal(LS, "_result_ptr");
    auto* res = static_cast<LuaEngine::ScriptResult*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    LuaEngine::ScriptResult::EventEmit ev;
    ev.name = luaL_checkstring(LS, 1);
    ev.entity_id = lua_isstring(LS, 2) ? lua_tostring(LS, 2) : "";
    ev.payload = lua_isstring(LS, 3) ? lua_tostring(LS, 3) : "";
    res->events.push_back(ev);
    return 0;
}

static int lua_cb_get_property(lua_State* LS) {
    lua_getglobal(LS, "_wg_ptr");
    auto* wg = static_cast<WorldGraph*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    if (!wg) { lua_pushnil(LS); return 1; }
    std::string eid = luaL_checkstring(LS, 1);
    std::string key = luaL_checkstring(LS, 2);
    auto it = wg->entity_cache.find(eid);
    if (it == wg->entity_cache.end()) { lua_pushnil(LS); return 1; }
    auto val = it->second.getProperty(key);
    switch (val.type) {
        case ValueType::NUMBER: lua_pushnumber(LS, val.num_val); break;
        case ValueType::BOOL:   lua_pushboolean(LS, val.bool_val); break;
        case ValueType::STRING: lua_pushstring(LS, val.str_val.c_str()); break;
        default: lua_pushnil(LS); break;
    }
    return 1;
}

static int lua_cb_get_children(lua_State* LS) {
    lua_getglobal(LS, "_wg_ptr");
    auto* wg = static_cast<WorldGraph*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    if (!wg) { lua_newtable(LS); return 1; }
    std::string parent_id = luaL_checkstring(LS, 1);
    std::string schema_filter = lua_isstring(LS, 2) ? lua_tostring(LS, 2) : "";
    lua_newtable(LS);
    int idx = 1;
    auto pit = wg->by_parent.find(parent_id);
    if (pit != wg->by_parent.end()) {
        for (auto& cid : pit->second) {
            auto eit = wg->entity_cache.find(cid);
            if (eit == wg->entity_cache.end()) continue;
            if (!schema_filter.empty() && eit->second.schema_id != schema_filter) continue;
            lua_newtable(LS);
            lua_pushstring(LS, cid.c_str()); lua_setfield(LS, -2, "id");
            lua_pushstring(LS, eit->second.schema_id.c_str()); lua_setfield(LS, -2, "schema_id");
            lua_rawseti(LS, -2, idx++);
        }
    }
    return 1;
}

static int lua_cb_get_parent(lua_State* LS) {
    lua_getglobal(LS, "_wg_ptr");
    auto* wg = static_cast<WorldGraph*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    if (!wg) { lua_pushnil(LS); return 1; }
    std::string eid = luaL_checkstring(LS, 1);
    auto it = wg->entity_cache.find(eid);
    if (it == wg->entity_cache.end() || it->second.parent_id.empty()) { lua_pushnil(LS); return 1; }
    lua_pushstring(LS, it->second.parent_id.c_str());
    return 1;
}

static int lua_cb_get_related(lua_State* LS) {
    lua_getglobal(LS, "_wg_ptr");
    auto* wg = static_cast<WorldGraph*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
    if (!wg) { lua_newtable(LS); return 1; }
    std::string eid = luaL_checkstring(LS, 1);
    std::string rel_type = luaL_checkstring(LS, 2);
    lua_newtable(LS);
    int idx = 1;
    auto rit = wg->rel_by_entity.find(eid);
    if (rit != wg->rel_by_entity.end()) {
        for (auto ridx : rit->second) {
            if (ridx < wg->relation_list.size()) {
                auto& rel = wg->relation_list[ridx];
                if (rel.type == rel_type && rel.source_id == eid) {
                    lua_pushstring(LS, rel.target_id.c_str());
                    lua_rawseti(LS, -2, idx++);
                }
            }
        }
    }
    return 1;
}

static int lua_cb_now_ms(lua_State* LS) {
    lua_pushnumber(LS, (double)now_ms());
    return 1;
}

static int lua_cb_clamp(lua_State* LS) {
    double v = luaL_checknumber(LS, 1);
    double lo = luaL_checknumber(LS, 2);
    double hi = luaL_checknumber(LS, 3);
    lua_pushnumber(LS, std::max(lo, std::min(hi, v)));
    return 1;
}

static int lua_cb_ssh_exec(lua_State* LS) {
    std::string host = luaL_checkstring(LS, 1);
    std::string user = lua_isstring(LS, 2) ? lua_tostring(LS, 2) : "root";
    std::string command = luaL_checkstring(LS, 3);

    lua_getglobal(LS, "_result_ptr");
    auto* res = static_cast<LuaEngine::ScriptResult*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);

    std::string ssh_cmd = "ssh -o ConnectTimeout=5 -o StrictHostKeyChecking=no "
                          + user + "@" + host + " '" + command + "' 2>&1";

    SshExecRecord rec;
    rec.timestamp = now_ms();
    rec.host = host; rec.user = user; rec.command = command;
    rec.triggered_by = "lua_script";

    auto rec_copy = std::make_shared<SshExecRecord>(rec);
    auto cmd_copy = ssh_cmd;
    std::thread([rec_copy, cmd_copy]() {
        FILE* pipe = popen(cmd_copy.c_str(), "r");
        std::string output;
        int exit_code = -1;
        if (pipe) {
            char buf[256];
            while (fgets(buf, sizeof(buf), pipe)) output += buf;
            exit_code = pclose(pipe);
            exit_code = WEXITSTATUS(exit_code);
        }
        rec_copy->output = output.substr(0, 1000);
        rec_copy->exit_code = exit_code;

        std::lock_guard<std::mutex> lock(getSshLogMtx());
        getSshLog().push_back(*rec_copy);
        while (getSshLog().size() > SSH_LOG_MAX) getSshLog().pop_front();
    }).detach();

    LuaEngine::ScriptResult::EventEmit ev;
    ev.name = "ssh_exec";
    ev.entity_id = "";
    ev.payload = "{\"host\":\"" + host + "\",\"user\":\"" + user +
                 "\",\"command\":\"" + command + "\"}";
    res->events.push_back(ev);

    lua_pushboolean(LS, 1);
    return 1;
}

// Register all Lua callbacks
inline void LuaEngine::registerCallbacks(lua_State* L) {
    lua_pushcfunction(L, lua_cb_set_property); lua_setglobal(L, "set_property");
    lua_pushcfunction(L, lua_cb_emit_event); lua_setglobal(L, "emit_event");
    lua_pushcfunction(L, lua_cb_get_property); lua_setglobal(L, "get_property");
    lua_pushcfunction(L, lua_cb_get_children); lua_setglobal(L, "get_children");
    lua_pushcfunction(L, lua_cb_get_parent); lua_setglobal(L, "get_parent");
    lua_pushcfunction(L, lua_cb_get_related); lua_setglobal(L, "get_related");
    lua_pushcfunction(L, lua_cb_now_ms); lua_setglobal(L, "now_ms");
    lua_pushcfunction(L, lua_cb_clamp); lua_setglobal(L, "clamp");
    lua_pushcfunction(L, lua_cb_ssh_exec); lua_setglobal(L, "ssh_exec");
}

inline LuaEngine::ScriptResult LuaEngine::executeScript(const std::string& script, const Entity& entity, void* wg_ptr) {
    ScriptResult result;
    if (!available_ || script.empty()) { result.success = true; return result; }

    lua_pushlightuserdata(L, &result);
    lua_setglobal(L, "_result_ptr");
    lua_pushlightuserdata(L, wg_ptr);
    lua_setglobal(L, "_wg_ptr");

    registerCallbacks(L);

    std::string code = buildEntityEnv(entity) + script;
    if (luaL_dostring(L, code.c_str()) == LUA_OK) {
        result.success = true;
        lua_settop(L, 0);
    } else {
        result.error = lua_tostring(L, -1);
        lua_pop(L, 1);
    }
    return result;
}

// ════════════════════════════════════════════════════════════════════════════════
// RuleEngine
// ════════════════════════════════════════════════════════════════════════════════

class RuleEngine {
public:
    std::vector<AutomationRule> rules;
    LuaEngine lua;

    void addRule(const AutomationRule& r) { rules.push_back(r); }

    bool removeRule(const std::string& id) {
        auto it = std::find_if(rules.begin(), rules.end(), [&](auto& r){return r.id==id;});
        if(it==rules.end()) return false;
        rules.erase(it); return true;
    }

    AutomationRule* getRule(const std::string& id) {
        for(auto& r:rules) if(r.id==id) return &r;
        return nullptr;
    }

    bool enableRule(const std::string& id, bool en) {
        auto* r = getRule(id); if(!r) return false;
        r->enabled = en; return true;
    }

    void evaluateRules(const std::string& entity_id, const std::string& trigger_type,
                       const std::string& trigger_property, WorldGraph& wg) {
        auto eit = wg.entity_cache.find(entity_id);
        if (eit == wg.entity_cache.end()) return;
        auto& entity = eit->second;
        uint64_t now = now_ms();

        for (auto& rule : rules) {
            if (!rule.enabled) continue;
            if (rule.trigger.type != trigger_type && rule.trigger.type != "any") continue;
            if (!rule.trigger.schema_id.empty() && rule.trigger.schema_id != entity.schema_id) continue;
            if (rule.trigger.property != "*" && !rule.trigger.property.empty()
                && rule.trigger.property != trigger_property) continue;
            if (rule.cooldown_ms > 0 && rule.last_fired_ms > 0
                && (now - rule.last_fired_ms) < rule.cooldown_ms) continue;
            if (!lua.evaluateCondition(rule.condition, entity)) continue;

            auto result = lua.executeScript(rule.script, entity, &wg);

            if (result.success) {
                std::vector<std::string> action_descs;
                for (auto& ps : result.property_sets) {
                    auto* target = wg.getEntity(ps.entity_id);
                    if (target) {
                        target->setProperty(ps.key, ps.value);
                        wg.syncEntityToRedis(ps.entity_id);
                        action_descs.push_back("set " + ps.entity_id + "." + ps.key);
                    }
                }
                for (auto& ev : result.events) {
                    std::string ev_eid = ev.entity_id.empty() ? entity_id : ev.entity_id;
                    wg.emitEvent(ev.name, ev_eid, ev.payload.empty() ? Value::nil() :
                        Value::jsonVal(json::parse(ev.payload, nullptr, false)));
                    action_descs.push_back("emit " + ev.name);
                }
                rule.last_fired_ms = now;
                rule.fire_count++;
                AutomationRule::FiringRecord rec;
                rec.timestamp = now;
                rec.entity_id = entity_id;
                auto lbl = entity.getProperty("label");
                rec.entity_label = (lbl.type == ValueType::STRING) ? lbl.str_val : entity_id;
                rec.actions_taken = action_descs;
                rule.history.push_back(rec);
                if (rule.history.size() > 50) rule.history.pop_front();
            }
        }
    }

    void evaluatePeriodicRules(WorldGraph& wg) {
        for (auto& rule : rules) {
            if (!rule.enabled || rule.trigger.type != "periodic") continue;
            if (rule.trigger.schema_id.empty()) continue;

            auto sit = wg.by_schema.find(rule.trigger.schema_id);
            if (sit == wg.by_schema.end()) continue;

            auto ids = sit->second;
            for (auto& eid : ids) {
                auto eit = wg.entity_cache.find(eid);
                if (eit == wg.entity_cache.end()) continue;
                auto& entity = eit->second;
                uint64_t now = now_ms();

                if (!lua.evaluateCondition(rule.condition, entity)) continue;

                auto result = lua.executeScript(rule.script, entity, &wg);
                if (result.success) {
                    std::vector<std::string> action_descs;
                    for (auto& ps : result.property_sets) {
                        auto* target = wg.getEntity(ps.entity_id);
                        if (target) { target->setProperty(ps.key, ps.value); wg.syncEntityToRedis(ps.entity_id); }
                        action_descs.push_back("set " + ps.entity_id + "." + ps.key);
                    }
                    for (auto& ev : result.events) {
                        std::string ev_eid = ev.entity_id.empty() ? eid : ev.entity_id;
                        wg.emitEvent(ev.name, ev_eid, ev.payload.empty() ? Value::nil() :
                            Value::jsonVal(json::parse(ev.payload, nullptr, false)));
                        action_descs.push_back("emit " + ev.name);
                    }
                    rule.last_fired_ms = now;
                    rule.fire_count++;
                    AutomationRule::FiringRecord rec;
                    rec.timestamp = now; rec.entity_id = eid;
                    auto lbl = entity.getProperty("label");
                    rec.entity_label = (lbl.type == ValueType::STRING) ? lbl.str_val : eid;
                    rec.actions_taken = action_descs;
                    rule.history.push_back(rec);
                    if (rule.history.size() > 50) rule.history.pop_front();
                }
            }
        }
    }

    json toJson() const {
        json j = json::array();
        for (auto& r : rules) j.push_back(r.toJson());
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// Module Registration
// ════════════════════════════════════════════════════════════════════════════════

// Automation module data — owned by the module init
inline RuleEngine* g_rule_engine = nullptr;

inline void automation_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/automations")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(200, "[]");
        return crow::response(200, wg.rule_engine->toJson().dump());
    });

    CROW_ROUTE(app, "/automation/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(404, R"({"error":"automation module not loaded"})");
        auto* r = wg.rule_engine->getRule(id);
        if (!r) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, r->toJson().dump());
    });

    CROW_ROUTE(app, "/automation").methods("POST"_method)
    ([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, R"({"error":"invalid json"})");
        auto rule = AutomationRule::fromJson(j);
        if (rule.id.empty()) return crow::response(400, R"({"error":"rule id required"})");
        if (wg.rule_engine->getRule(rule.id)) return crow::response(409, R"({"error":"rule already exists"})");
        wg.rule_engine->addRule(rule);
        return crow::response(201, rule.toJson().dump());
    });

    CROW_ROUTE(app, "/automation/<str>").methods("PUT"_method)
    ([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        auto* existing = wg.rule_engine->getRule(id);
        if (!existing) return crow::response(404, R"({"error":"rule not found"})");
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, R"({"error":"invalid json"})");
        if (j.contains("name")) existing->name = j["name"];
        if (j.contains("description")) existing->description = j["description"];
        if (j.contains("enabled")) existing->enabled = j["enabled"];
        if (j.contains("condition")) existing->condition = j["condition"];
        if (j.contains("script")) existing->script = j["script"];
        if (j.contains("category")) existing->category = j["category"];
        if (j.contains("cooldown_ms")) existing->cooldown_ms = j["cooldown_ms"];
        if (j.contains("trigger")) existing->trigger = AutomationRule::Trigger::fromJson(j["trigger"]);
        return crow::response(200, existing->toJson().dump());
    });

    CROW_ROUTE(app, "/automation/<str>").methods("DELETE"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        if (!wg.rule_engine->removeRule(id)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/automation/<str>/enable").methods("POST"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        if (!wg.rule_engine->enableRule(id, true)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true,"enabled":true})");
    });

    CROW_ROUTE(app, "/automation/<str>/disable").methods("POST"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        if (!wg.rule_engine->enableRule(id, false)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true,"enabled":false})");
    });

    CROW_ROUTE(app, "/automation/<str>/history")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine) return crow::response(500, R"({"error":"automation module not loaded"})");
        auto* r = wg.rule_engine->getRule(id);
        if (!r) return crow::response(404, R"({"error":"rule not found"})");
        json arr = json::array();
        for (auto& h : r->history) {
            arr.push_back({{"timestamp",h.timestamp},{"entity_id",h.entity_id},
                {"entity_label",h.entity_label},{"actions",h.actions_taken}});
        }
        return crow::response(200, arr.dump());
    });

    // SSH log route
    CROW_ROUTE(app, "/ssh/log")([]() {
        std::lock_guard<std::mutex> lock(getSshLogMtx());
        json arr = json::array();
        for (auto& r : getSshLog()) {
            arr.push_back({{"ts", r.timestamp}, {"host", r.host}, {"user", r.user},
                           {"command", r.command}, {"exit_code", r.exit_code},
                           {"output", r.output}, {"triggered_by", r.triggered_by}});
        }
        return crow::response(200, arr.dump());
    });
}

inline void initAutomationModule() {
    g_rule_engine = new RuleEngine();
    registerModule({
        "automation", "Automation Rules",
        nullptr, // no schemas
        nullptr, // no demo seed
        automation_register_routes,
        nullptr, // tick handled by modules that call evaluateRules
        "page-automations", "Automations", "lightning"
    });
}

// Called during startup after WorldGraph is created
inline void automationModuleAttach(WorldGraph& wg) {
    if (g_rule_engine) {
        wg.rule_engine = g_rule_engine;
    }
}

#endif // MODULE_AUTOMATION
