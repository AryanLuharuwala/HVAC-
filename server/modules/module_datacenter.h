// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: DATACENTER — Rack/CPU Node schemas, demo scene, thermal sim
// Compile flag: -DMODULE_DATACENTER
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_DATACENTER

#include "core.h"

#ifdef MODULE_AUTOMATION
#include "module_automation.h"
#endif

// ════════════════════════════════════════════════════════════════════════════════
// Datacenter Schema Registration
// ════════════════════════════════════════════════════════════════════════════════

inline void registerDatacenterSchemas(WorldGraph& wg) {
    auto S = ValueType::STRING;
    auto N = ValueType::NUMBER;

    wg.registerSchema(makeSchema("rack",
        {{"label",S},{"rack_units",N},{"power_draw_w",N},{"max_power_w",N},
         {"inlet_temp_c",N},{"exhaust_temp_c",N},{"cpu_load_pct",N},
         {"fan_speed_pct",N},{"status",S},{"ssh_host",S},{"ssh_user",S},
         {"alert_temp_c",N},{"critical_temp_c",N}},
        {"spatial","container"}, {"cpu_node"}));

    wg.registerSchema(makeSchema("cpu_node",
        {{"label",S},{"cores",N},{"cpu_temp_c",N},{"load_pct",N},
         {"memory_used_pct",N},{"power_draw_w",N},{"status",S},
         {"os",S},{"ip_address",S}},
        {"spatial"}, {},
        {{"command", ChannelDirection::IN, {}, ""}}));

    wg.setSchemaVisual("rack", "/assets/icons/rack.svg");
    wg.setSchemaVisual("cpu_node", "/assets/icons/cpu_node.svg");
}

// ════════════════════════════════════════════════════════════════════════════════
// Datacenter Demo Scene
// ════════════════════════════════════════════════════════════════════════════════

inline void setupDatacenterDemo(WorldGraph& wg) {
    auto N = [](double v) { return Value::number(v); };
    auto S = [](const std::string& s) { return Value::string(s); };

    // Datacenter floor (basement level)
    float dc_z = -4.0f;
    wg.createEntity("floor-dc", "floor", "bldg-surds-tower", {
        {"level", N(0)}, {"label", S("Datacenter (B1)")}, {"height_m", N(4)}, {"area_sqm", N(800)}
    }, "surds-corp");
    auto* dcf = wg.getEntity("floor-dc");
    if (dcf) dcf->bounds = AABB3f{{-25, -15, dc_z}, {25, 15, dc_z + 4}};

    // Server room
    wg.createEntity("room-dc-main", "room", "floor-dc", {
        {"name", S("Datacenter Hall")}, {"room_type", S("server_room")}, {"area_sqm", N(600)},
        {"ceiling_height_m", N(4)}, {"target_temp_c", N(20)}, {"occupancy_max", N(5)},
        {"current_occupancy", N(0)}, {"thermal_resistance", N(4.0)}, {"window_area_sqm", N(0)},
        {"current_temp_c", N(20)}, {"current_humidity", N(40)},
        {"current_co2_ppm", N(400)}, {"comfort_score", N(90)}, {"energy_mode", S("normal")}
    }, "surds-corp");
    auto* dcroom = wg.getEntity("room-dc-main");
    if (dcroom) dcroom->bounds = AABB3f{{-20, -12, dc_z}, {20, 12, dc_z + 4}};

    // CRAC unit (air handler for datacenter)
    wg.createEntity("ahu-dc", "air_handler", "floor-dc", {
        {"fan_speed_pct", N(80)}, {"filter_status", S("clean")}, {"coil_temp_c", N(10)},
        {"cfm_output", N(5000)}, {"design_cfm", N(8000)}, {"status", S("running")},
        {"supply_temp_c", N(16)}, {"return_temp_c", N(28)}
    }, "surds-corp");

    // Racks: 3 rows of 4 racks = 12 racks
    struct RackSpec { std::string id, label, ssh_host; float x, y; int units; float power; };
    std::vector<RackSpec> racks = {
        {"rack-a1","Rack A1","10.0.1.1", -16,-8, 42, 4500},
        {"rack-a2","Rack A2","10.0.1.2", -16,-2, 42, 3800},
        {"rack-a3","Rack A3","10.0.1.3", -16, 4, 42, 5200},
        {"rack-a4","Rack A4","10.0.1.4", -16,10, 42, 4100},
        {"rack-b1","Rack B1","10.0.2.1",  -4,-8, 42, 6000},
        {"rack-b2","Rack B2","10.0.2.2",  -4,-2, 42, 5500},
        {"rack-b3","Rack B3","10.0.2.3",  -4, 4, 42, 4800},
        {"rack-b4","Rack B4","10.0.2.4",  -4,10, 42, 3200},
        {"rack-c1","Rack C1","10.0.3.1",   8,-8, 42, 7200},
        {"rack-c2","Rack C2","10.0.3.2",   8,-2, 42, 5800},
        {"rack-c3","Rack C3","10.0.3.3",   8, 4, 42, 4500},
        {"rack-c4","Rack C4","10.0.3.4",   8,10, 42, 3900},
    };

    int node_num = 1;
    for (auto& rk : racks) {
        float inlet = 18 + (rk.power / 7200.0f) * 6;
        float exhaust = inlet + (rk.power / 1000.0f) * 2;
        float load = (rk.power / 7200.0f) * 100;
        wg.createEntity(rk.id, "rack", "room-dc-main", {
            {"label", S(rk.label)}, {"rack_units", N(rk.units)},
            {"power_draw_w", N(rk.power)}, {"max_power_w", N(8000)},
            {"inlet_temp_c", N(inlet)}, {"exhaust_temp_c", N(exhaust)},
            {"cpu_load_pct", N(load)}, {"fan_speed_pct", N(40 + load * 0.5)},
            {"status", S("online")}, {"ssh_host", S(rk.ssh_host)},
            {"ssh_user", S("admin")},
            {"alert_temp_c", N(30)}, {"critical_temp_c", N(35)}
        }, "surds-corp");
        auto* re = wg.getEntity(rk.id);
        if (re) {
            re->position = Vec3f{rk.x, 0, rk.y};
            re->bounds = AABB3f{{rk.x, rk.y, dc_z}, {rk.x + 2.0f, rk.y + 4.0f, dc_z + 2.0f}};
        }
        wg.addRelation({"cooled_by", rk.id, "ahu-dc", {}});

        // 2 CPU nodes per rack
        for (int n = 0; n < 2; n++) {
            std::string nid = "node-" + std::to_string(node_num++);
            float cpu_temp = inlet + 15 + (rand() % 10);
            float nload = 20 + rand() % 60;
            wg.createEntity(nid, "cpu_node", rk.id, {
                {"label", S(rk.label + " Node " + std::to_string(n+1))},
                {"cores", N(64)}, {"cpu_temp_c", N(cpu_temp)},
                {"load_pct", N(nload)}, {"memory_used_pct", N(30 + rand() % 50)},
                {"power_draw_w", N(rk.power / 2.0 * (nload / 100.0))},
                {"status", S("online")}, {"os", S("Linux")},
                {"ip_address", S(rk.ssh_host)}
            }, "surds-corp");
            wg.addRelation({"hosted_in", nid, rk.id, {}});
        }

        // Temp sensor per rack
        std::string tsid = "sensor-rack-" + rk.id;
        wg.createEntity(tsid, "sensor", rk.id, {
            {"sensor_type", S("temperature")}, {"reading", N(exhaust)}, {"unit", S("°C")},
            {"location_desc", S(rk.label + " exhaust")}, {"min_threshold", N(10)},
            {"max_threshold", N(30)}, {"status", S("online")}, {"battery_pct", N(100)}
        }, "surds-corp");
        wg.addRelation({"monitors", tsid, rk.id, {}});
    }

    // ── Datacenter Automation Rules ──
#ifdef MODULE_AUTOMATION
    if (wg.rule_engine) {
        // Rule 8: Rack Exhaust Temp Alert → SSH fan boost
        {
            AutomationRule r;
            r.id = "rule-rack-temp-alert"; r.name = "Rack Temp Alert → Fan Boost";
            r.description = "When a rack's exhaust temperature exceeds alert_temp_c, "
                             "SSHes into the host to boost fan speed and emits an alert.";
            r.trigger = {"property_change", "rack", "exhaust_temp_c", ""};
            r.condition = "entity.props.exhaust_temp_c > entity.props.alert_temp_c";
            r.script = R"(
local host = entity.props.ssh_host
local user = entity.props.ssh_user
if host ~= "" then
    ssh_exec(host, user, "ipmitool raw 0x30 0x30 0x01 0x00 && ipmitool raw 0x30 0x30 0x02 0xff")
end
set_property(entity.id, "fan_speed_pct", 100)
emit_event("rack_temp_alert", entity.id,
    '{"exhaust_temp":' .. tostring(entity.props.exhaust_temp_c) ..
    ',"threshold":' .. tostring(entity.props.alert_temp_c) ..
    ',"action":"fan_boost_via_ssh"}')
)";
            r.category = "thermal"; r.cooldown_ms = 60000;
            wg.rule_engine->addRule(r);
        }

        // Rule 9: Rack Critical Temp → SSH shutdown workloads
        {
            AutomationRule r;
            r.id = "rule-rack-temp-critical"; r.name = "Rack Critical Temp → Throttle";
            r.description = "When exhaust temperature exceeds critical_temp_c, SSHes into host "
                             "to throttle CPU frequency and migrates workloads.";
            r.trigger = {"property_change", "rack", "exhaust_temp_c", ""};
            r.condition = "entity.props.exhaust_temp_c > entity.props.critical_temp_c";
            r.script = R"(
local host = entity.props.ssh_host
local user = entity.props.ssh_user
if host ~= "" then
    ssh_exec(host, user, "cpupower frequency-set -u 1.5GHz")
    ssh_exec(host, user, "systemctl stop non-critical.target")
end
set_property(entity.id, "status", "throttled")
emit_event("rack_temp_critical", entity.id,
    '{"exhaust_temp":' .. tostring(entity.props.exhaust_temp_c) ..
    ',"action":"cpu_throttle_and_service_stop"}')
)";
            r.category = "safety"; r.cooldown_ms = 120000;
            wg.rule_engine->addRule(r);
        }

        // Rule 10: Rack High Load → SSH load balance
        {
            AutomationRule r;
            r.id = "rule-rack-load-balance"; r.name = "High Load → Rebalance";
            r.description = "When a rack's CPU load exceeds 90%, SSHes to trigger container "
                             "migration to balance load across racks.";
            r.trigger = {"property_change", "rack", "cpu_load_pct", ""};
            r.condition = "entity.props.cpu_load_pct > 90";
            r.script = R"(
local host = entity.props.ssh_host
local user = entity.props.ssh_user
if host ~= "" then
    ssh_exec(host, user, "kubectl drain $(hostname) --ignore-daemonsets --delete-emptydir-data")
end
emit_event("rack_load_rebalance", entity.id,
    '{"load_pct":' .. tostring(entity.props.cpu_load_pct) ..
    ',"action":"container_drain"}')
)";
            r.category = "maintenance"; r.cooldown_ms = 300000;
            wg.rule_engine->addRule(r);
        }
    }
#endif
}

// ════════════════════════════════════════════════════════════════════════════════
// Datacenter Thermal Simulation
// ════════════════════════════════════════════════════════════════════════════════

inline void datacenterSimulationTick(WorldGraph& wg, float dt) {
    auto racks = wg.queryBySchema("rack");
    for (auto* rack : racks) {
        float load = rack->getProperty("cpu_load_pct").asNumber();
        float max_power = rack->getProperty("max_power_w").asNumber();
        float power = max_power * (0.3f + 0.7f * load / 100.0f);

        // Simulate load fluctuation
        float load_delta = ((rand() % 100) - 50) / 25.0f;
        if (rand() % 100 < 5) load_delta += (rand() % 20) - 5; // occasional spike
        load = std::max(5.0f, std::min(100.0f, load + load_delta));

        // Inlet temp from datacenter room
        float room_temp = 20;
        auto* parent = wg.getEntity(rack->parent_id);
        if (parent) room_temp = parent->getProperty("current_temp_c").asNumber();

        float inlet = room_temp + (load / 100.0f) * 2.0f;
        float exhaust = inlet + (power / 1000.0f) * 2.5f;

        rack->setProperty("cpu_load_pct", Value::number(load));
        rack->setProperty("power_draw_w", Value::number(power));
        rack->setProperty("inlet_temp_c", Value::number(inlet));
        rack->setProperty("exhaust_temp_c", Value::number(exhaust));
        rack->setProperty("fan_speed_pct", Value::number(std::min(100.0f, 30 + load * 0.7f)));
        wg.syncEntityToRedis(rack->id);

        // Update child CPU nodes
        auto nodes = wg.descendants(rack->id, "cpu_node");
        for (auto* node : nodes) {
            float nload = node->getProperty("load_pct").asNumber();
            nload += ((rand() % 100) - 50) / 30.0f;
            nload = std::max(5.0f, std::min(100.0f, nload));
            float cpu_temp = inlet + 10 + nload * 0.25f;
            node->setProperty("load_pct", Value::number(nload));
            node->setProperty("cpu_temp_c", Value::number(cpu_temp));
            node->setProperty("power_draw_w", Value::number(power / (float)nodes.size() * (nload / 100.0f)));
            wg.syncEntityToRedis(node->id);
        }

        // Update rack exhaust sensor reading
        auto rack_sensors = wg.descendants(rack->id, "sensor");
        for (auto* s : rack_sensors) {
            if (s->getProperty("sensor_type").str_val == "temperature") {
                s->setProperty("reading", Value::number(exhaust));
                wg.syncEntityToRedis(s->id);
            }
        }

#ifdef MODULE_AUTOMATION
        if (wg.rule_engine) {
            wg.rule_engine->evaluateRules(rack->id, "property_change", "exhaust_temp_c", wg);
            wg.rule_engine->evaluateRules(rack->id, "property_change", "cpu_load_pct", wg);
        }
#endif
    }
}

// ════════════════════════════════════════════════════════════════════════════════
// Routes
// ════════════════════════════════════════════════════════════════════════════════

inline void datacenter_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/datacenter/racks")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        auto racks = wg.queryBySchema("rack");
        for (auto* r : racks) {
            json rj;
            rj["id"] = r->id;
            rj["label"] = r->getProperty("label").str_val;
            rj["power_draw_w"] = r->getProperty("power_draw_w").asNumber();
            rj["max_power_w"] = r->getProperty("max_power_w").asNumber();
            rj["inlet_temp_c"] = r->getProperty("inlet_temp_c").asNumber();
            rj["exhaust_temp_c"] = r->getProperty("exhaust_temp_c").asNumber();
            rj["cpu_load_pct"] = r->getProperty("cpu_load_pct").asNumber();
            rj["fan_speed_pct"] = r->getProperty("fan_speed_pct").asNumber();
            rj["status"] = r->getProperty("status").str_val;
            rj["ssh_host"] = r->getProperty("ssh_host").str_val;
            rj["alert_temp_c"] = r->getProperty("alert_temp_c").asNumber();
            rj["critical_temp_c"] = r->getProperty("critical_temp_c").asNumber();
            // Child nodes
            json nodes = json::array();
            auto children = wg.descendants(r->id, "cpu_node");
            for (auto* n : children) {
                nodes.push_back({{"id", n->id}, {"label", n->getProperty("label").str_val},
                    {"cpu_temp_c", n->getProperty("cpu_temp_c").asNumber()},
                    {"load_pct", n->getProperty("load_pct").asNumber()},
                    {"memory_used_pct", n->getProperty("memory_used_pct").asNumber()},
                    {"power_draw_w", n->getProperty("power_draw_w").asNumber()},
                    {"status", n->getProperty("status").str_val},
                    {"ip_address", n->getProperty("ip_address").str_val}});
            }
            rj["nodes"] = nodes;
            arr.push_back(rj);
        }
        return crow::response(200, arr.dump());
    });
}

inline void initDatacenterModule() {
    registerModule({
        "datacenter", "Datacenter",
        registerDatacenterSchemas,
        setupDatacenterDemo,
        datacenter_register_routes,
        [](WorldGraph& wg, float dt) { datacenterSimulationTick(wg, dt); },
        "page-datacenter", "Datacenter", "server"
    });
}

#endif // MODULE_DATACENTER
