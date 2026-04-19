// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: ANALYTICS — Scripts, Movement Tracking, Occupant Simulation
// Compile flag: -DMODULE_ANALYTICS
// Requires: MODULE_AUTOMATION (for Lua)
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_ANALYTICS

#include "core.h"

#ifdef MODULE_AUTOMATION
#include "module_automation.h"
#endif

// ════════════════════════════════════════════════════════════════════════════════
// AnalyticsScript
// ════════════════════════════════════════════════════════════════════════════════

struct AnalyticsScript {
    std::string id;
    std::string name;
    std::string description;
    bool enabled = true;
    std::string schedule;
    std::string target_schema;
    std::string script;

    struct Result {
        uint64_t timestamp;
        std::string entity_id;
        json data;
    };
    std::deque<Result> results;
    uint64_t last_run_ms = 0;
    uint64_t run_count = 0;
    std::string last_error;

    json toJson() const {
        json j = {{"id",id},{"name",name},{"description",description},{"enabled",enabled},
                  {"schedule",schedule},{"target_schema",target_schema},{"script",script},
                  {"last_run_ms",last_run_ms},{"run_count",run_count},{"last_error",last_error}};
        j["results"] = json::array();
        int limit = 20;
        for (auto it = results.rbegin(); it != results.rend() && limit-- > 0; ++it)
            j["results"].push_back({{"timestamp",it->timestamp},{"entity_id",it->entity_id},{"data",it->data}});
        return j;
    }
    static AnalyticsScript fromJson(const json& j) {
        AnalyticsScript s;
        s.id = j.value("id",""); s.name = j.value("name",""); s.description = j.value("description","");
        s.enabled = j.value("enabled",true); s.schedule = j.value("schedule","on_demand");
        s.target_schema = j.value("target_schema",""); s.script = j.value("script","");
        return s;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// Movement Analytics
// ════════════════════════════════════════════════════════════════════════════════

struct MovementPoint {
    float x, y;
    uint64_t timestamp;
    std::string room_id;
    int occupant_id = 0;
};

struct DwellRecord {
    std::string room_id;
    uint64_t enter_ms = 0, exit_ms = 0;
    float avg_x = 0, avg_y = 0;
};

class MovementAnalytics {
public:
    std::deque<MovementPoint> trail;
    size_t max_trail = 10000;

    struct RoomGrid {
        std::string room_id;
        float origin_x, origin_y, width, height;
        int cols, rows;
        float cell_size;
        std::vector<int> cells;
        void init(float ox, float oy, float w, float h, float cs = 0.5f) {
            origin_x = ox; origin_y = oy; width = w; height = h; cell_size = cs;
            cols = std::max(1, (int)std::ceil(w / cs));
            rows = std::max(1, (int)std::ceil(h / cs));
            cells.assign(cols * rows, 0);
        }
        void addHit(float wx, float wy) {
            int c = (int)((wx - origin_x) / cell_size);
            int r = (int)((wy - origin_y) / cell_size);
            if (c >= 0 && c < cols && r >= 0 && r < rows) cells[r * cols + c]++;
        }
        int maxCount() const { int m = 0; for (int v : cells) m = std::max(m, v); return m; }
        json toJson() const {
            json j;
            j["room_id"] = room_id; j["origin"] = {origin_x, origin_y};
            j["width"] = width; j["height"] = height;
            j["cols"] = cols; j["rows"] = rows; j["cell_size"] = cell_size;
            j["max_count"] = maxCount();
            j["cells"] = cells;
            return j;
        }
    };
    std::unordered_map<std::string, RoomGrid> room_grids;

    struct RoomDwell {
        uint64_t first_detection_ms = 0;
        uint64_t last_detection_ms = 0;
        int total_detections = 0;
        float total_dwell_seconds = 0;
        int visit_count = 0;
        float avg_dwell_seconds = 0;
    };
    std::unordered_map<std::string, RoomDwell> dwell_stats;

    void initRoomGrid(const std::string& room_id, float x0, float y0, float x1, float y1) {
        RoomGrid g;
        g.room_id = room_id;
        g.init(x0, y0, x1 - x0, y1 - y0, 0.5f);
        room_grids[room_id] = std::move(g);
    }

    void recordDwell(const std::string& room_id, uint64_t ts) {
        if (room_id.empty()) return;
        auto& d = dwell_stats[room_id];
        d.total_detections++;
        if (d.last_detection_ms == 0 || (ts - d.last_detection_ms) > 300000) {
            if (d.last_detection_ms > 0 && d.first_detection_ms > 0) {
                float dur = (d.last_detection_ms - d.first_detection_ms) / 1000.0f;
                d.total_dwell_seconds += dur;
                d.visit_count++;
                d.avg_dwell_seconds = d.visit_count > 0 ? d.total_dwell_seconds / d.visit_count : 0;
            }
            d.first_detection_ms = ts;
        }
        d.last_detection_ms = ts;
    }

    std::string findRoomAt(float x, float y, WorldGraph& wg) {
        for (auto& [id, e] : wg.entity_cache) {
            if (e.schema_id != "room" || !e.bounds) continue;
            if (x >= e.bounds->min.x && x <= e.bounds->max.x &&
                y >= e.bounds->min.z && y <= e.bounds->max.z) return id;
        }
        return "";
    }

    json trailJson(int limit = 500) const {
        json arr = json::array();
        int start = std::max(0, (int)trail.size() - limit);
        for (int i = start; i < (int)trail.size(); i++) {
            auto& p = trail[i];
            arr.push_back({{"x", p.x}, {"y", p.y}, {"ts", p.timestamp}, {"room", p.room_id}, {"oid", p.occupant_id}});
        }
        return arr;
    }

    json dwellJson() const {
        json obj = json::object();
        for (auto& [rid, d] : dwell_stats) {
            float cur_dwell = 0;
            if (d.last_detection_ms > d.first_detection_ms)
                cur_dwell = (d.last_detection_ms - d.first_detection_ms) / 1000.0f;
            float total = d.total_dwell_seconds + cur_dwell;
            int visits = d.visit_count + (d.first_detection_ms > 0 ? 1 : 0);
            obj[rid] = {{"total_detections", d.total_detections},
                        {"total_dwell_s", total}, {"visit_count", visits},
                        {"avg_dwell_s", visits > 0 ? total / visits : 0},
                        {"current_dwell_s", cur_dwell}};
        }
        return obj;
    }

    json heatmapGridsJson() const {
        json arr = json::array();
        for (auto& [id, g] : room_grids) arr.push_back(g.toJson());
        return arr;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// Occupant Simulation
// ════════════════════════════════════════════════════════════════════════════════

struct OccupantWalker {
    int id;
    std::string room_id;
    float x, y;
    float target_x, target_y;
    float speed;
    bool active = false;

    void init(int _id, const std::string& rid, float x0, float y0, float x1, float y1) {
        id = _id; room_id = rid; active = true;
        speed = 0.3f + (rand() % 100) / 200.0f;
        x = x0 + (float)(rand() % 1000) / 1000.0f * (x1 - x0);
        y = y0 + (float)(rand() % 1000) / 1000.0f * (y1 - y0);
        pickNewTarget(x0, y0, x1, y1);
    }

    void pickNewTarget(float x0, float y0, float x1, float y1) {
        float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f;
        float hw = (x1 - x0) * 0.5f, hh = (y1 - y0) * 0.5f;
        if (rand() % 10 < 3) {
            target_x = cx + ((float)(rand() % 1000) / 1000.0f - 0.5f) * hw * 0.4f;
            target_y = cy + ((float)(rand() % 1000) / 1000.0f - 0.5f) * hh * 0.4f;
        } else {
            target_x = x0 + (float)(rand() % 1000) / 1000.0f * (x1 - x0);
            target_y = y0 + (float)(rand() % 1000) / 1000.0f * (y1 - y0);
        }
    }

    bool step(float dt_seconds, float x0, float y0, float x1, float y1) {
        if (!active) return false;
        float dx = target_x - x, dy = target_y - y;
        float dist = std::sqrt(dx * dx + dy * dy);
        if (dist < 0.1f) { pickNewTarget(x0, y0, x1, y1); return true; }
        float move = speed * dt_seconds;
        if (move >= dist) { x = target_x; y = target_y; }
        else { x += dx / dist * move; y += dy / dist * move; }
        x = std::max(x0 + 0.1f, std::min(x1 - 0.1f, x));
        y = std::max(y0 + 0.1f, std::min(y1 - 0.1f, y));
        return true;
    }
};

class OccupantSimulation {
public:
    std::vector<OccupantWalker> walkers;
    int next_id = 1;

    void syncToOccupancy(WorldGraph& wg) {
        auto rooms = wg.queryBySchema("room");
        std::unordered_map<std::string, int> walker_count;
        for (auto& w : walkers) if (w.active) walker_count[w.room_id]++;
        for (auto* room : rooms) {
            int desired = (int)room->getProperty("current_occupancy").asNumber();
            int current = walker_count[room->id];
            if (!room->bounds) continue;
            float x0 = room->bounds->min.x, y0 = room->bounds->min.z;
            float x1 = room->bounds->max.x, y1 = room->bounds->max.z;
            if (desired > current) {
                for (int i = 0; i < desired - current; i++) {
                    OccupantWalker w;
                    w.init(next_id++, room->id, x0, y0, x1, y1);
                    walkers.push_back(w);
                }
            } else if (desired < current) {
                int to_remove = current - desired;
                for (auto& w : walkers) {
                    if (to_remove <= 0) break;
                    if (w.active && w.room_id == room->id) { w.active = false; to_remove--; }
                }
            }
        }
        if (walkers.size() > 200) {
            walkers.erase(std::remove_if(walkers.begin(), walkers.end(),
                [](const OccupantWalker& w) { return !w.active; }), walkers.end());
        }
    }

    void step(float dt_seconds, WorldGraph& wg, MovementAnalytics& analytics, uint64_t now) {
        for (auto& w : walkers) {
            if (!w.active) continue;
            auto it = wg.entity_cache.find(w.room_id);
            if (it == wg.entity_cache.end() || !it->second.bounds) continue;
            float x0 = it->second.bounds->min.x, y0 = it->second.bounds->min.z;
            float x1 = it->second.bounds->max.x, y1 = it->second.bounds->max.z;
            if (w.step(dt_seconds, x0, y0, x1, y1)) {
                MovementPoint pt;
                pt.x = w.x; pt.y = w.y; pt.timestamp = now;
                pt.room_id = w.room_id; pt.occupant_id = w.id;
                analytics.trail.push_back(pt);
                while (analytics.trail.size() > analytics.max_trail) analytics.trail.pop_front();
                auto git = analytics.room_grids.find(w.room_id);
                if (git != analytics.room_grids.end()) git->second.addHit(w.x, w.y);
                analytics.recordDwell(w.room_id, now);
            }
        }
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// Analytics Script Runner (needs Lua from automation module)
// ════════════════════════════════════════════════════════════════════════════════

inline std::unordered_map<std::string, AnalyticsScript> g_analytics_scripts;
inline MovementAnalytics* g_movement_analytics = nullptr;
inline OccupantSimulation* g_occupant_sim = nullptr;

inline void runAnalyticsScript(const std::string& script_id, WorldGraph& wg) {
    auto it = g_analytics_scripts.find(script_id);
    if (it == g_analytics_scripts.end() || !it->second.enabled) return;
    auto& script = it->second;

#ifdef MODULE_AUTOMATION
    if (!wg.rule_engine) { script.last_error = "Lua not available"; return; }
    lua_State* L = wg.rule_engine->lua.getState();
    if (!L) { script.last_error = "Lua not available"; return; }

    std::vector<std::string> target_ids;
    if (script.target_schema.empty()) {
        for (auto& [eid, _] : wg.entity_cache) target_ids.push_back(eid);
    } else {
        auto sit = wg.by_schema.find(script.target_schema);
        if (sit != wg.by_schema.end()) target_ids = sit->second;
    }

    json collected_results = json::object();
    lua_pushlightuserdata(L, &collected_results);
    lua_setglobal(L, "_analytics_results");
    lua_pushcfunction(L, [](lua_State* LS) -> int {
        lua_getglobal(LS, "_analytics_results");
        auto* results = static_cast<json*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
        std::string key = luaL_checkstring(LS, 1);
        static std::function<json(lua_State*, int)> toJ = [](lua_State* L2, int idx) -> json {
            int t = lua_type(L2, idx);
            if (t == LUA_TNUMBER) return lua_tonumber(L2, idx);
            if (t == LUA_TBOOLEAN) return (bool)lua_toboolean(L2, idx);
            if (t == LUA_TSTRING) return std::string(lua_tostring(L2, idx));
            if (t == LUA_TTABLE) {
                json obj = json::object();
                lua_pushnil(L2);
                while (lua_next(L2, idx < 0 ? idx - 1 : idx) != 0) {
                    std::string k;
                    if (lua_type(L2, -2) == LUA_TSTRING) k = lua_tostring(L2, -2);
                    else k = std::to_string((int)lua_tonumber(L2, -2));
                    obj[k] = toJ(L2, -1);
                    lua_pop(L2, 1);
                }
                return obj;
            }
            return nullptr;
        };
        (*results)[key] = toJ(LS, 2);
        return 0;
    });
    lua_setglobal(L, "log_result");
    lua_pushlightuserdata(L, &wg);
    lua_setglobal(L, "_wg_ptr");

    for (auto& eid : target_ids) {
        auto eit = wg.entity_cache.find(eid);
        if (eit == wg.entity_cache.end()) continue;
        collected_results = json::object();
        std::string code = LuaEngine::buildEntityEnv(eit->second) + script.script;
        if (luaL_dostring(L, code.c_str()) == LUA_OK) {
            lua_settop(L, 0);
            if (!collected_results.empty()) {
                AnalyticsScript::Result r;
                r.timestamp = now_ms(); r.entity_id = eid; r.data = collected_results;
                script.results.push_back(r);
                if (script.results.size() > 200) script.results.pop_front();
            }
        } else {
            script.last_error = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
    }
    script.last_run_ms = now_ms();
    script.run_count++;
#else
    script.last_error = "Analytics scripts require MODULE_AUTOMATION";
#endif
}

inline void runPeriodicAnalytics(WorldGraph& wg) {
    uint64_t now = now_ms();
    for (auto& [id, script] : g_analytics_scripts) {
        if (!script.enabled || script.schedule == "on_demand") continue;
        uint64_t interval = 0;
        if (script.schedule == "every_tick") interval = 0;
        else if (script.schedule == "every_5s") interval = 5000;
        else if (script.schedule == "every_30s") interval = 30000;
        else if (script.schedule == "every_60s") interval = 60000;
        else continue;
        if (interval > 0 && script.last_run_ms > 0 && (now - script.last_run_ms) < interval) continue;
        runAnalyticsScript(id, wg);
    }
}

// ════════════════════════════════════════════════════════════════════════════════
// Routes
// ════════════════════════════════════════════════════════════════════════════════

inline void analytics_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    // Movement analytics
    CROW_ROUTE(app, "/analytics/trail")([](const crow::request& req) {
        if (!g_movement_analytics) return crow::response(200, "[]");
        int limit = req.url_params.get("limit") ? std::stoi(req.url_params.get("limit")) : 500;
        return crow::response(200, g_movement_analytics->trailJson(limit).dump());
    });

    CROW_ROUTE(app, "/analytics/dwell")([]() {
        if (!g_movement_analytics) return crow::response(200, "{}");
        return crow::response(200, g_movement_analytics->dwellJson().dump());
    });

    CROW_ROUTE(app, "/analytics/heatmap")([]() {
        if (!g_movement_analytics) return crow::response(200, "[]");
        return crow::response(200, g_movement_analytics->heatmapGridsJson().dump());
    });

    CROW_ROUTE(app, "/analytics/summary")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json summary;
        summary["trail_size"] = g_movement_analytics ? g_movement_analytics->trail.size() : 0;
        summary["room_grids"] = g_movement_analytics ? g_movement_analytics->room_grids.size() : 0;

        auto lights = wg.queryBySchema("light");
        int lights_on = 0, lights_total = (int)lights.size();
        float total_light_power = 0;
        json light_list = json::array();
        for (auto* l : lights) {
            bool on = l->getProperty("status").str_val == "on";
            if (on) { lights_on++; total_light_power += (float)l->getProperty("power_w").asNumber(); }
            light_list.push_back({{"id", l->id}, {"status", l->getProperty("status").str_val},
                                  {"brightness_pct", l->getProperty("brightness_pct").asNumber()},
                                  {"triggered_by", l->getProperty("triggered_by").str_val},
                                  {"parent", l->parent_id}});
        }
        summary["lights_on"] = lights_on;
        summary["lights_total"] = lights_total;
        summary["light_power_w"] = total_light_power;
        summary["lights"] = light_list;
        if (g_movement_analytics) summary["dwell"] = g_movement_analytics->dwellJson();
        return crow::response(200, summary.dump());
    });

    // Analytics scripts CRUD
    CROW_ROUTE(app, "/analytics/scripts")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, s] : g_analytics_scripts) arr.push_back(s.toJson());
        return crow::response(200, arr.dump());
    });

    CROW_ROUTE(app, "/analytics/scripts").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto s = AnalyticsScript::fromJson(j);
            if (s.id.empty()) s.id = "as-" + std::to_string(now_ms());
            g_analytics_scripts[s.id] = s;
            return crow::response(200, s.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_analytics_scripts.find(id);
        if (it == g_analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_analytics_scripts.find(id);
        if (it == g_analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        try {
            auto j = json::parse(req.body);
            auto s = AnalyticsScript::fromJson(j);
            s.id = id;
            s.results = std::move(it->second.results);
            s.run_count = it->second.run_count;
            g_analytics_scripts[id] = s;
            return crow::response(200, s.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = g_analytics_scripts.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>/run").methods("POST"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_analytics_scripts.find(id);
        if (it == g_analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        runAnalyticsScript(id, wg);
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>/results")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_analytics_scripts.find(id);
        if (it == g_analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        json arr = json::array();
        for (auto& r : it->second.results)
            arr.push_back({{"timestamp", r.timestamp}, {"entity_id", r.entity_id}, {"data", r.data}});
        return crow::response(200, arr.dump());
    });
}

inline void seedAnalyticsDemo(WorldGraph& wg) {
    if (!wg.analytics_scripts) return;
    {
        AnalyticsScript as;
        as.id = "as-temp-anomaly";
        as.name = "Temperature Anomaly Detector";
        as.description = "Flags rooms where temperature deviates >3°C from setpoint for extended periods";
        as.schedule = "every_30s";
        as.target_schema = "room";
        as.script = R"(
local temp = entity.props.current_temp_c or 22
local target = entity.props.target_temp_c or 22
local deviation = math.abs(temp - target)
if deviation > 3 then
    log_result("anomaly", {
        type = "temperature_deviation",
        severity = deviation > 5 and "critical" or "warning",
        current = temp,
        target = target,
        deviation = deviation
    })
end
)";
        (*wg.analytics_scripts)[as.id] = as;
    }
    {
        AnalyticsScript as;
        as.id = "as-energy-efficiency";
        as.name = "Energy Efficiency Score";
        as.description = "Calculates per-room energy efficiency based on occupancy vs HVAC output";
        as.schedule = "every_60s";
        as.target_schema = "room";
        as.script = R"(
local occ = entity.props.current_occupancy or 0
local temp = entity.props.current_temp_c or 22
local target = entity.props.target_temp_c or 22
local mode = entity.props.energy_mode or "normal"
local score = 100
if occ == 0 and mode ~= "eco" then score = score - 30 end
if math.abs(temp - target) > 2 then score = score - 20 end
if math.abs(temp - target) > 5 then score = score - 30 end
log_result("efficiency", {
    score = score,
    occupancy = occ,
    mode = mode,
    temp_delta = math.abs(temp - target)
})
)";
        (*wg.analytics_scripts)[as.id] = as;
    }
    {
        AnalyticsScript as;
        as.id = "as-co2-trend";
        as.name = "CO2 Trend Analyzer";
        as.description = "Tracks CO2 levels and predicts when ventilation action is needed";
        as.schedule = "every_30s";
        as.target_schema = "room";
        as.script = R"(
local co2 = entity.props.current_co2_ppm or 400
local threshold = 1000
local margin = threshold - co2
local risk = "low"
if margin < 100 then risk = "high"
elseif margin < 300 then risk = "medium" end
log_result("co2_trend", {
    current_ppm = co2,
    threshold = threshold,
    margin = margin,
    risk = risk
})
)";
        (*wg.analytics_scripts)[as.id] = as;
    }
    {
        AnalyticsScript as;
        as.id = "as-comfort-index";
        as.name = "Comfort Index Calculator";
        as.description = "Computes composite comfort score from temp, humidity, CO2, and occupancy";
        as.schedule = "every_60s";
        as.target_schema = "room";
        as.script = R"(
local temp = entity.props.current_temp_c or 22
local humidity = entity.props.current_humidity_pct or 50
local co2 = entity.props.current_co2_ppm or 400
local target = entity.props.target_temp_c or 22
local temp_score = math.max(0, 100 - math.abs(temp - target) * 15)
local hum_score = math.max(0, 100 - math.abs(humidity - 50) * 2)
local co2_score = math.max(0, 100 - math.max(0, co2 - 400) * 0.15)
local comfort = temp_score * 0.5 + hum_score * 0.25 + co2_score * 0.25
log_result("comfort", {
    comfort_index = math.floor(comfort),
    temp_score = math.floor(temp_score),
    humidity_score = math.floor(hum_score),
    co2_score = math.floor(co2_score)
})
)";
        (*wg.analytics_scripts)[as.id] = as;
    }
}

inline void initAnalyticsModule() {
    g_movement_analytics = new MovementAnalytics();
    g_occupant_sim = new OccupantSimulation();
    registerModule({
        "analytics", "Analytics & Movement",
        nullptr, seedAnalyticsDemo,
        analytics_register_routes,
        nullptr,
        "page-analytics", "Analytics", "chart"
    });
}

inline void analyticsModuleAttach(WorldGraph& wg) {
    wg.analytics_scripts = &g_analytics_scripts;
    // Initialize room grids
    for (auto& [id, e] : wg.entity_cache) {
        if (e.schema_id == "room" && e.bounds && g_movement_analytics) {
            g_movement_analytics->initRoomGrid(id, e.bounds->min.x, e.bounds->min.z,
                                                    e.bounds->max.x, e.bounds->max.z);
        }
    }
}

#endif // MODULE_ANALYTICS
