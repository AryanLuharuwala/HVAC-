// ════════════════════════════════════════════════════════════════════════════════
// Surds Digital Twin Server — Modular Entry Point
// ════════════════════════════════════════════════════════════════════════════════
//
// Compile-time module selection:
//   -DMODULE_HVAC          HVAC schemas, demo scene, thermal simulation
//   -DMODULE_DATACENTER    Rack/CPU node schemas, datacenter simulation
//   -DMODULE_BMS_INGRESS   Power meters, substations, utility meters
//   -DMODULE_AUTOMATION    Lua rule engine, automation rules
//   -DMODULE_ANALYTICS     Analytics scripts, movement tracking
//   -DMODULE_ML            ML model registry & inference
//   -DMODULE_WORKFLOWS     Workflow definitions & instances
//
// Example: g++ -std=c++17 -O2 ... -DMODULE_HVAC -DMODULE_AUTOMATION ...
// ════════════════════════════════════════════════════════════════════════════════

#include "modules/core.h"

// ── Conditional module includes ──
#ifdef MODULE_AUTOMATION
#include "modules/module_automation.h"
#endif
#ifdef MODULE_ANALYTICS
#include "modules/module_analytics.h"
#endif
#ifdef MODULE_ML
#include "modules/module_ml.h"
#endif
#ifdef MODULE_WORKFLOWS
#include "modules/module_workflows.h"
#endif
#ifdef MODULE_HVAC
#include "modules/module_hvac.h"
#endif
#ifdef MODULE_DATACENTER
#include "modules/module_datacenter.h"
#endif
#ifdef MODULE_BMS_INGRESS
#include "modules/module_bms_ingress.h"
#endif

// ════════════════════════════════════════════════════════════════════════════════
// Main
// ════════════════════════════════════════════════════════════════════════════════

int main() {
    printf("═══ Surds Digital Twin Server ═══\n");

    // ── Register all compiled modules ──
#ifdef MODULE_AUTOMATION
    initAutomationModule();
    printf("  Module: Automation (Lua rule engine)\n");
#endif
#ifdef MODULE_ANALYTICS
    initAnalyticsModule();
    printf("  Module: Analytics & Movement\n");
#endif
#ifdef MODULE_ML
    initMLModule();
    printf("  Module: ML Models\n");
#endif
#ifdef MODULE_WORKFLOWS
    initWorkflowsModule();
    printf("  Module: Workflows\n");
#endif
#ifdef MODULE_HVAC
    initHVACModule();
    printf("  Module: HVAC\n");
#endif
#ifdef MODULE_DATACENTER
    initDatacenterModule();
    printf("  Module: Datacenter\n");
#endif
#ifdef MODULE_BMS_INGRESS
    initBMSIngressModule();
    printf("  Module: BMS Ingress\n");
#endif

    printf("  Modules registered: %zu\n", getModuleRegistry().size());

    // ── Connect to Redis ──
    Redis redis("127.0.0.1", 6379);
    if (!redis.ok()) {
        fprintf(stderr, "FATAL: Cannot connect to Redis on localhost:6379\n");
        return 1;
    }
    printf("  Redis: connected\n");
    redis.flushdb();

    // ── Create world graph ──
    WorldGraph wg(redis);

    // ── Module attach phase (set pointers before schemas/seeds) ──
#ifdef MODULE_AUTOMATION
    automationModuleAttach(wg);
#endif
#ifdef MODULE_ANALYTICS
    analyticsModuleAttach(wg);
#endif
#ifdef MODULE_ML
    mlModuleAttach(wg);
#endif

    // ── Register schemas from all modules ──
    for (auto& mod : getModuleRegistry()) {
        if (mod.register_schemas) mod.register_schemas(wg);
    }

    // ── Seed demo data from all modules ──
    for (auto& mod : getModuleRegistry()) {
        if (mod.seed_demo) mod.seed_demo(wg);
    }

    // ── Post-seed attach (analytics room grids need entities to exist) ──
#ifdef MODULE_ANALYTICS
    // Re-attach to initialize room grids now that entities are seeded
    analyticsModuleAttach(wg);
#endif

    printf("  World: %zu entities, %zu relations, %zu schemas\n",
           wg.entity_cache.size(), wg.relation_list.size(), wg.schema_cache.size());
    printf("  World: ready\n");

    // ── Occupant simulation (if analytics module is present) ──
#ifdef MODULE_ANALYTICS
    {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (g_occupant_sim) g_occupant_sim->syncToOccupancy(wg);
    }
#endif

    // ── Simulation thread ──
    std::atomic<bool> running{true};
    std::atomic<uint64_t> tick_count{0};
    std::thread sim_thread([&]() {
        while (running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            {
                std::lock_guard<std::mutex> lock(wg.mtx);

                // Run all module simulation ticks
                for (auto& mod : getModuleRegistry()) {
                    if (mod.simulation_tick) mod.simulation_tick(wg, 120.0f);
                }

                // Cross-cutting: advance workflows
#ifdef MODULE_WORKFLOWS
                advanceWorkflows(wg);
#endif

                // Cross-cutting: periodic analytics
#ifdef MODULE_ANALYTICS
                runPeriodicAnalytics(wg);
#endif

                // Cross-cutting: periodic ML models
#ifdef MODULE_ML
                runPeriodicMLModels(wg);
#endif

                // Occupant simulation step
#ifdef MODULE_ANALYTICS
                if (g_occupant_sim && g_movement_analytics) {
                    g_occupant_sim->syncToOccupancy(wg);
                    g_occupant_sim->step(120.0f, wg, *g_movement_analytics, now_ms());

                    // Update motion sensor detection_x/y from nearest walker
                    for (auto& w : g_occupant_sim->walkers) {
                        if (!w.active) continue;
                        auto motions = wg.descendants(w.room_id, "sensor");
                        for (auto* ms : motions) {
                            if (ms->getProperty("sensor_type").str_val != "motion") continue;
                            ms->setProperty("detection_x", Value::number(w.x));
                            ms->setProperty("detection_y", Value::number(w.y));
                        }
                    }
                }
#endif
            }
            tick_count++;
        }
    });

    // ── HTTP Server ──
    crow::SimpleApp app;

    // Serve GUI
    CROW_ROUTE(app, "/")([]() {
        std::ifstream f("../client/surds.html");
        if (!f.is_open()) f.open("client/surds.html");
        if (!f.is_open()) return crow::response(404, "surds.html not found");
        std::string html((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto resp = crow::response(200, html);
        resp.set_header("Content-Type", "text/html");
        return resp;
    });

    // Module GUI scripts
    CROW_ROUTE(app, "/gui/<path>")(
    [](const std::string& path) {
        if (path.find("..") != std::string::npos) return crow::response(403, "forbidden");
        std::string fpath = "../client/gui/" + path;
        std::ifstream f(fpath, std::ios::binary);
        if (!f.is_open()) { fpath = "client/gui/" + path; f.open(fpath, std::ios::binary); }
        if (!f.is_open()) return crow::response(404);
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto resp = crow::response(200, content);
        resp.set_header("Content-Type", "application/javascript");
        return resp;
    });

    // Static assets
    CROW_ROUTE(app, "/assets/<path>")(
    [](const std::string& path) {
        if (path.find("..") != std::string::npos) return crow::response(403, "forbidden");
        std::string fpath = "../client/assets/" + path;
        std::ifstream f(fpath, std::ios::binary);
        if (!f.is_open()) { fpath = "client/assets/" + path; f.open(fpath, std::ios::binary); }
        if (!f.is_open()) return crow::response(404);
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto resp = crow::response(200, content);
        auto endsWith = [](const std::string& s, const std::string& suffix) {
            return s.size() >= suffix.size() && s.compare(s.size()-suffix.size(), suffix.size(), suffix) == 0;
        };
        if (endsWith(path, ".svg")) resp.set_header("Content-Type", "image/svg+xml");
        else if (endsWith(path, ".png")) resp.set_header("Content-Type", "image/png");
        else if (endsWith(path, ".json")) resp.set_header("Content-Type", "application/json");
        return resp;
    });

    // ── State (full world dump) ──
    CROW_ROUTE(app, "/state")([&wg, &tick_count](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        std::string principal = req.url_params.get("principal") ? req.url_params.get("principal") : "";
        json state;
        state["tick"] = tick_count.load();
        state["schemas"] = json::object();
        for (auto& [id, s] : wg.schema_cache) {
            auto sj = s.toJson();
            if (wg.schema_visuals.count(id)) {
                sj["icon"] = wg.schema_visuals[id].icon_url;
                sj["model"] = wg.schema_visuals[id].model_url;
            }
            state["schemas"][id] = sj;
        }
        if (principal.empty()) {
            state["entities"] = json::object();
            for (auto& [id, e] : wg.entity_cache) state["entities"][id] = e.toJson();
        } else {
            state["entities"] = json::object();
            auto filtered = wg.queryEntitiesFiltered(principal);
            for (auto& ej : filtered) state["entities"][ej["id"].get<std::string>()] = ej;
        }
        state["relations"] = json::array();
        for (auto& r : wg.relation_list) state["relations"].push_back(r.toJson());
        state["principals"] = json::object();
        for (auto& [id, p] : wg.principals) state["principals"][id] = p.toJson();
        return crow::response(200, state.dump());
    });

    // ── Entity CRUD ──
    CROW_ROUTE(app, "/entity").methods("POST"_method)
    ([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, "invalid json");
        std::string id = j.value("id", "ent-" + std::to_string(now_ms()));
        std::string schema = j.value("schema", "");
        std::string parent = j.value("parent", "");
        std::string owner = j.value("owner", "");
        std::unordered_map<std::string, Value> props;
        if (j.contains("properties"))
            for (auto& [k, v] : j["properties"].items()) {
                if (v.is_number()) props[k] = Value::number(v.get<double>());
                else if (v.is_string()) props[k] = Value::string(v.get<std::string>());
                else if (v.is_boolean()) props[k] = Value::boolean(v.get<bool>());
            }
        auto* e = wg.createEntity(id, schema, parent, props, owner);
        if (!e) return crow::response(400, "create failed");
        if (j.contains("position")) {
            auto& p = j["position"];
            e->position = Vec3f{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
        }
        if (j.contains("bounds")) {
            auto& b = j["bounds"];
            AABB3f box;
            box.min = {b["min"][0].get<float>(), b["min"][1].get<float>(), b["min"][2].get<float>()};
            box.max = {b["max"][0].get<float>(), b["max"][1].get<float>(), b["max"][2].get<float>()};
            e->bounds = box;
        }
        wg.syncEntityToRedis(id);
        return crow::response(201, e->toJson().dump());
    });

    CROW_ROUTE(app, "/entity/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "not found");
        auto j = e->toJson();
        j["relations"] = json::array();
        for (auto* r : wg.getRelations(id)) j["relations"].push_back(r->toJson());
        return crow::response(200, j.dump());
    });

    CROW_ROUTE(app, "/entity/<str>").methods("DELETE"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        return wg.removeEntity(id) ? crow::response(200, R"({"ok":true})") : crow::response(404);
    });

    CROW_ROUTE(app, "/entity/<str>/property").methods("POST"_method)
    ([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404);
        auto j = json::parse(req.body, nullptr, false);
        for (auto& [k, v] : j.items()) {
            if (v.is_number()) e->setProperty(k, Value::number(v.get<double>()));
            else if (v.is_string()) e->setProperty(k, Value::string(v.get<std::string>()));
            else if (v.is_boolean()) e->setProperty(k, Value::boolean(v.get<bool>()));
        }
        wg.syncEntityToRedis(id);
        return crow::response(200, R"({"ok":true})");
    });

    // ── Geometry update ──
    CROW_ROUTE(app, "/entity/<str>/geometry").methods("POST"_method)
    ([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404);
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, "invalid json");
        if (j.contains("position")) {
            auto& p = j["position"];
            e->position = Vec3f{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
        }
        if (j.contains("bounds")) {
            auto& b = j["bounds"];
            AABB3f box;
            box.min = {b["min"][0].get<float>(), b["min"][1].get<float>(), b["min"][2].get<float>()};
            box.max = {b["max"][0].get<float>(), b["max"][1].get<float>(), b["max"][2].get<float>()};
            e->bounds = box;
        }
        wg.syncEntityToRedis(id);
        return crow::response(200, e->toJson().dump());
    });

    // ── Schemas ──
    CROW_ROUTE(app, "/schemas")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json result = json::object();
        for (auto& [id, s] : wg.schema_cache) {
            auto sj = s.toJson();
            if (wg.schema_visuals.count(id)) {
                sj["icon"] = wg.schema_visuals[id].icon_url;
                sj["model"] = wg.schema_visuals[id].model_url;
            }
            result[id] = sj;
        }
        return crow::response(200, result.dump());
    });

    // ── Relations ──
    CROW_ROUTE(app, "/relation").methods("POST"_method)
    ([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto j = json::parse(req.body, nullptr, false);
        Relation r; r.type = j["type"]; r.source_id = j["source"]; r.target_id = j["target"];
        wg.addRelation(std::move(r));
        return crow::response(201, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/relation").methods("DELETE"_method)
    ([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto j = json::parse(req.body, nullptr, false);
        wg.removeRelation(j["source"], j["target"], j["type"]);
        return crow::response(200, R"({"ok":true})");
    });

    // ── Events ──
    CROW_ROUTE(app, "/events")([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        std::string eid = req.url_params.get("entity") ? req.url_params.get("entity") : "";
        uint64_t since = req.url_params.get("since") ? std::stoull(req.url_params.get("since")) : 0;
        auto events = wg.getEventHistory(eid, since);
        json arr = json::array();
        int limit = 200;
        for (auto it = events.rbegin(); it != events.rend() && limit-- > 0; ++it)
            arr.push_back((*it)->toJson());
        return crow::response(200, arr.dump());
    });

    // ── Channel history ──
    CROW_ROUTE(app, "/entity/<str>/channel/<str>/history")
    ([&wg](const std::string& eid, const std::string& ch) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* e = wg.getEntity(eid);
        if (!e) return crow::response(404);
        auto it = e->channels.find(ch);
        if (it == e->channels.end()) return crow::response(404);
        json arr = json::array();
        for (auto& [ts, v] : it->second.history)
            arr.push_back({{"ts", ts}, {"value", v.toJson()}});
        return crow::response(200, arr.dump());
    });

    // ── Channel push ──
    CROW_ROUTE(app, "/entity/<str>/channel/<str>/push").methods("POST"_method)
    ([&wg](const crow::request& req, const std::string& eid, const std::string& ch) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto j = json::parse(req.body, nullptr, false);
        Value val;
        if (j.contains("value")) {
            if (j["value"].is_number()) val = Value::number(j["value"].get<double>());
            else if (j["value"].is_string()) val = Value::string(j["value"].get<std::string>());
            else val = Value::jsonVal(j["value"]);
        }
        wg.pushChannelData(eid, ch, val);
        return crow::response(200, R"({"ok":true})");
    });

    // ── Principals ──
    CROW_ROUTE(app, "/principals")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, p] : wg.principals) arr.push_back(p.toJson());
        return crow::response(200, arr.dump());
    });

    // ── Modules list ──
    CROW_ROUTE(app, "/modules")([]() {
        json arr = json::array();
        for (auto& mod : getModuleRegistry()) {
            arr.push_back({{"id", mod.id}, {"label", mod.label},
                           {"gui_page_id", mod.gui_page_id}, {"gui_nav_label", mod.gui_nav_label},
                           {"gui_nav_icon", mod.gui_nav_icon}});
        }
        return crow::response(200, arr.dump());
    });

    // ── Reset ──
    CROW_ROUTE(app, "/reset").methods("POST"_method)
    ([&wg, &redis, &tick_count]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        wg.entity_cache.clear(); wg.relation_list.clear(); wg.rel_by_entity.clear();
        wg.by_schema.clear(); wg.by_parent.clear(); wg.principals.clear();
        wg.event_history.clear(); wg.workflow_defs.clear(); wg.workflow_instances.clear();
        wg.schema_cache.clear(); wg.schema_visuals.clear();
        redis.flushdb();
        for (auto& mod : getModuleRegistry()) {
            if (mod.register_schemas) mod.register_schemas(wg);
        }
        for (auto& mod : getModuleRegistry()) {
            if (mod.seed_demo) mod.seed_demo(wg);
        }
        tick_count = 0;
        return crow::response(200, R"({"ok":true})");
    });

    // ── Performance ──
    CROW_ROUTE(app, "/perf")([&wg, &tick_count]() {
        json j;
        j["tick"] = tick_count.load();
        j["entities"] = wg.entity_cache.size();
        j["relations"] = wg.relation_list.size();
        j["schemas"] = wg.schema_cache.size();
        j["events"] = wg.event_history.size();
        j["modules"] = getModuleRegistry().size();
        return crow::response(200, j.dump());
    });

    // ── Register module-specific routes ──
    for (auto& mod : getModuleRegistry()) {
        if (mod.register_routes) mod.register_routes(app, wg, tick_count);
    }

    printf("  Server: starting on http://localhost:9090\n");
    app.port(9090).multithreaded().run();

    running = false;
    sim_thread.join();
    return 0;
}
