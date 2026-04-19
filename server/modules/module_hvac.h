// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: HVAC — Schemas, Demo Scene, Thermal Simulation, Dashboard
// Compile flag: -DMODULE_HVAC
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_HVAC

#include "core.h"

#ifdef MODULE_AUTOMATION
#include "module_automation.h"
#endif

// ════════════════════════════════════════════════════════════════════════════════
// HVAC Schema Registration
// ════════════════════════════════════════════════════════════════════════════════

inline void registerHVACSchemas(WorldGraph& wg) {
    auto S = ValueType::STRING;
    auto N = ValueType::NUMBER;

    wg.registerSchema(makeSchema("building",
        {{"name",S},{"address",S},{"floors_count",N},{"lat",N},{"lon",N},{"gross_area_sqm",N}},
        {"spatial","stationary","container"}, {"floor","ac_unit","chiller"}));

    wg.registerSchema(makeSchema("floor",
        {{"level",N},{"label",S},{"height_m",N},{"area_sqm",N}},
        {"container"}, {"room","hvac_duct","air_handler"}));

    wg.registerSchema(makeSchema("room",
        {{"name",S},{"room_type",S},{"area_sqm",N},{"ceiling_height_m",N},
         {"target_temp_c",N},{"occupancy_max",N},{"current_occupancy",N},
         {"thermal_resistance",N},{"window_area_sqm",N},
         {"current_temp_c",N},{"current_humidity",N},{"current_co2_ppm",N},
         {"comfort_score",N},{"energy_mode",S}},
        {"spatial","container"}, {"sensor","thermostat","damper","light"}));

    wg.registerSchema(makeSchema("ac_unit",
        {{"model",S},{"capacity_btu",N},{"mode",S},{"setpoint_c",N},
         {"current_power_w",N},{"fan_speed",S},{"cop",N},{"status",S},{"supply_temp_c",N}},
        {"spatial"}, {},
        {{"command", ChannelDirection::IN, {}, ""}, {"status_report", ChannelDirection::OUT, {}, ""}}));

    wg.registerSchema(makeSchema("sensor",
        {{"sensor_type",S},{"reading",N},{"unit",S},{"location_desc",S},
         {"min_threshold",N},{"max_threshold",N},{"status",S},{"battery_pct",N},
         {"detection_x",N},{"detection_y",N},{"last_motion_ms",N},{"controls_light",S}},
        {"spatial"}, {},
        {{"reading", ChannelDirection::IN, {}, ""}}));

    wg.registerSchema(makeSchema("light",
        {{"label",S},{"status",S},{"brightness_pct",N},{"auto_mode",S},
         {"triggered_by",S},{"on_since_ms",N},{"off_delay_s",N},{"power_w",N}},
        {"spatial"}, {}));

    wg.registerSchema(makeSchema("thermostat",
        {{"setpoint_c",N},{"mode",S},{"hysteresis",N},
         {"occupied_setpoint_c",N},{"unoccupied_setpoint_c",N}},
        {"spatial"}, {},
        {{"setpoint_change", ChannelDirection::IN, {}, ""}}));

    wg.registerSchema(makeSchema("hvac_duct",
        {{"duct_type",S},{"diameter_mm",N},{"material",S},{"length_m",N},
         {"current_cfm",N},{"design_cfm",N}},
        {"spatial"}));

    wg.registerSchema(makeSchema("damper",
        {{"position_pct",N},{"damper_type",S},{"linked_duct_id",S},{"status",S}},
        {"spatial"}));

    wg.registerSchema(makeSchema("air_handler",
        {{"fan_speed_pct",N},{"filter_status",S},{"coil_temp_c",N},
         {"cfm_output",N},{"design_cfm",N},{"status",S},
         {"supply_temp_c",N},{"return_temp_c",N}},
        {"spatial"}));

    wg.registerSchema(makeSchema("chiller",
        {{"capacity_tons",N},{"cop",N},{"supply_temp_c",N},{"return_temp_c",N},
         {"power_kw",N},{"status",S}},
        {"spatial"}));

    // Schema visuals
    wg.setSchemaVisual("building", "/assets/icons/building.svg");
    wg.setSchemaVisual("floor", "/assets/icons/floor.svg");
    wg.setSchemaVisual("room", "/assets/icons/room.svg");
    wg.setSchemaVisual("sensor", "/assets/icons/sensor.svg");
    wg.setSchemaVisual("ac_unit", "/assets/icons/ac_unit.svg");
    wg.setSchemaVisual("thermostat", "/assets/icons/thermostat.svg");
    wg.setSchemaVisual("hvac_duct", "/assets/icons/duct.svg");
    wg.setSchemaVisual("damper", "/assets/icons/damper.svg");
    wg.setSchemaVisual("air_handler", "/assets/icons/air_handler.svg");
    wg.setSchemaVisual("chiller", "/assets/icons/chiller.svg");
    wg.setSchemaVisual("light", "/assets/icons/light.svg");
}

// ════════════════════════════════════════════════════════════════════════════════
// HVAC Demo Scene — "SURDS TOWER"
// ════════════════════════════════════════════════════════════════════════════════

inline void setupHVACDemo(WorldGraph& wg) {
    double bldg_lat = 40.7128, bldg_lon = -74.0060;
    auto N = [](double v) { return Value::number(v); };
    auto S = [](const std::string& s) { return Value::string(s); };

    // Building
    auto* bldg = wg.createEntity("bldg-surds-tower", "building", "", {
        {"name", S("Surds Tower")}, {"address", S("100 Digital Twin Ave, NYC")},
        {"floors_count", N(3)}, {"lat", N(bldg_lat)}, {"lon", N(bldg_lon)}, {"gross_area_sqm", N(4500)}
    }, "surds-corp");
    if (bldg) { bldg->position = Vec3f{(float)bldg_lat, (float)bldg_lon, 0}; bldg->bounds = AABB3f{{-30,-20,0},{30,20,12}}; }
    wg.updateSpatialIndex("bldg-surds-tower", bldg_lat, bldg_lon);

    struct RoomSpec { std::string id, name, type; float area, x, y, w, d; float target_temp; };
    struct FloorSpec { std::string id; int level; std::string label; std::vector<RoomSpec> rooms; };

    std::vector<FloorSpec> floors = {
        {"floor-1", 1, "Ground Floor", {
            {"room-lobby", "Lobby", "lobby", 120, -25, -15, 20, 30, 22},
            {"room-server", "Server Room", "server_room", 40, -5, -15, 10, 10, 18},
            {"room-conf-a", "Conference A", "conference", 60, -5, -5, 15, 10, 22},
            {"room-open-1", "Open Office 1", "office", 200, 10, -15, 20, 30, 22}
        }},
        {"floor-2", 2, "Second Floor", {
            {"room-office-2a", "Office 2A", "office", 50, -25, -15, 12, 15, 22},
            {"room-office-2b", "Office 2B", "office", 50, -13, -15, 12, 15, 22},
            {"room-office-2c", "Office 2C", "office", 50, -25, 0, 12, 15, 22},
            {"room-office-2d", "Office 2D", "office", 50, -13, 0, 12, 15, 22},
            {"room-kitchen", "Kitchen", "kitchen", 40, 0, -15, 10, 15, 23},
            {"room-conf-b", "Conference B", "conference", 80, 10, -15, 20, 30, 22}
        }},
        {"floor-3", 3, "Third Floor", {
            {"room-exec", "Executive Suite", "office", 100, -25, -15, 25, 30, 21},
            {"room-break", "Break Room", "kitchen", 40, 0, -15, 10, 15, 23},
            {"room-office-3a", "Office 3A", "office", 50, 10, -15, 10, 15, 22},
            {"room-office-3b", "Office 3B", "office", 50, 20, -15, 10, 15, 22}
        }}
    };

    int sensor_num = 1;
    for (auto& fs : floors) {
        float z_base = (fs.level - 1) * 4.0f;
        wg.createEntity(fs.id, "floor", "bldg-surds-tower", {
            {"level", N(fs.level)}, {"label", S(fs.label)}, {"height_m", N(4)}, {"area_sqm", N(1500)}
        }, "surds-corp");
        auto* fe = wg.getEntity(fs.id);
        if (fe) fe->bounds = AABB3f{{-30, -20, z_base}, {30, 20, z_base + 4}};

        std::string ahu_id = "ahu-" + fs.id;
        wg.createEntity(ahu_id, "air_handler", fs.id, {
            {"fan_speed_pct", N(60)}, {"filter_status", S("clean")}, {"coil_temp_c", N(12)},
            {"cfm_output", N(2000)}, {"design_cfm", N(3000)}, {"status", S("running")},
            {"supply_temp_c", N(14)}, {"return_temp_c", N(24)}
        }, "surds-corp");

        wg.createEntity("duct-supply-" + fs.id, "hvac_duct", fs.id, {
            {"duct_type", S("supply")}, {"diameter_mm", N(400)}, {"material", S("galvanized_steel")},
            {"length_m", N(40)}, {"current_cfm", N(2000)}, {"design_cfm", N(3000)}
        }, "surds-corp");
        wg.createEntity("duct-return-" + fs.id, "hvac_duct", fs.id, {
            {"duct_type", S("return")}, {"diameter_mm", N(350)}, {"material", S("galvanized_steel")},
            {"length_m", N(40)}, {"current_cfm", N(1800)}, {"design_cfm", N(2800)}
        }, "surds-corp");
        wg.addRelation({"feeds_into", ahu_id, "duct-supply-" + fs.id, {}});
        wg.addRelation({"returns_to", "duct-return-" + fs.id, ahu_id, {}});

        for (auto& rs : fs.rooms) {
            float base_temp = rs.target_temp + ((rand() % 40) - 20) / 10.0f;
            float base_humidity = 45.0f + ((rand() % 20) - 10) / 5.0f;
            float base_co2 = 420.0f + (rand() % 80);
            int init_occ = (rs.type == "lobby") ? 2 + rand() % 4 :
                           (rs.type == "conference") ? rand() % 3 :
                           (rs.type == "server_room") ? 0 : rand() % 3;
            wg.createEntity(rs.id, "room", fs.id, {
                {"name", S(rs.name)}, {"room_type", S(rs.type)}, {"area_sqm", N(rs.area)},
                {"ceiling_height_m", N(3)}, {"target_temp_c", N(rs.target_temp)},
                {"occupancy_max", N(rs.type == "lobby" ? 50 : rs.type == "conference" ? 20 : 8)},
                {"current_occupancy", N(init_occ)},
                {"thermal_resistance", N(2.5)}, {"window_area_sqm", N(rs.area * 0.15)},
                {"current_temp_c", N(base_temp)}, {"current_humidity", N(base_humidity)},
                {"current_co2_ppm", N(base_co2)}, {"comfort_score", N(85)},
                {"energy_mode", S("normal")}
            }, "surds-corp");
            auto* re = wg.getEntity(rs.id);
            if (re) re->bounds = AABB3f{{rs.x, rs.y, z_base}, {rs.x + rs.w, rs.y + rs.d, z_base + 3}};

            wg.addRelation({"serves", "duct-supply-" + fs.id, rs.id, {}});
            wg.addRelation({"returns_to", rs.id, "duct-return-" + fs.id, {}});

            auto makeSensor = [&](const std::string& stype, const std::string& unit, double reading, double min_t, double max_t) {
                std::string sid = "sensor-" + std::to_string(sensor_num++);
                wg.createEntity(sid, "sensor", rs.id, {
                    {"sensor_type", S(stype)}, {"reading", N(reading)}, {"unit", S(unit)},
                    {"location_desc", S(rs.name)}, {"min_threshold", N(min_t)}, {"max_threshold", N(max_t)},
                    {"status", S("online")}, {"battery_pct", N(100)}
                }, "surds-corp");
                wg.addRelation({"monitors", sid, rs.id, {}});
            };
            makeSensor("temperature", "°C", base_temp, 16, 28);
            makeSensor("humidity", "%", base_humidity, 20, 70);
            makeSensor("co2", "ppm", base_co2, 0, 1000);
            makeSensor("occupancy", "count", init_occ, 0, rs.type == "lobby" ? 50 : 20);

            std::string motion_id = "motion-" + rs.id;
            std::string light_id = "light-" + rs.id;
            wg.createEntity(motion_id, "sensor", rs.id, {
                {"sensor_type", S("motion")}, {"reading", N(0)}, {"unit", S("bool")},
                {"location_desc", S(rs.name)}, {"min_threshold", N(0)}, {"max_threshold", N(1)},
                {"status", S("online")}, {"battery_pct", N(95)},
                {"detection_x", N(rs.x + rs.w / 2.0)}, {"detection_y", N(rs.y + rs.d / 2.0)},
                {"last_motion_ms", N(0)}, {"controls_light", S(light_id)}
            }, "surds-corp");
            auto* me = wg.getEntity(motion_id);
            if (me) me->position = Vec3f{rs.x + rs.w / 2.0f, 2.8f, rs.y + rs.d / 2.0f};
            wg.addRelation({"monitors", motion_id, rs.id, {}});

            wg.createEntity(light_id, "light", rs.id, {
                {"label", S(rs.name + " Light")}, {"status", S("off")}, {"brightness_pct", N(0)},
                {"auto_mode", S("motion")}, {"triggered_by", S(motion_id)},
                {"on_since_ms", N(0)}, {"off_delay_s", N(300)}, {"power_w", N(60)}
            }, "surds-corp");
            auto* le = wg.getEntity(light_id);
            if (le) le->position = Vec3f{rs.x + rs.w / 2.0f, 2.9f, rs.y + rs.d / 2.0f};
            wg.addRelation({"controls", motion_id, light_id, {}});

            std::string tstat_id = "tstat-" + rs.id;
            wg.createEntity(tstat_id, "thermostat", rs.id, {
                {"setpoint_c", N(rs.target_temp)}, {"mode", S("auto")}, {"hysteresis", N(0.5)},
                {"occupied_setpoint_c", N(rs.target_temp)}, {"unoccupied_setpoint_c", N(rs.target_temp + 3)}
            }, "surds-corp");

            std::string damp_id = "damper-" + rs.id;
            wg.createEntity(damp_id, "damper", rs.id, {
                {"position_pct", N(50)}, {"damper_type", S("VAV")},
                {"linked_duct_id", S("duct-supply-" + fs.id)}, {"status", S("normal")}
            }, "surds-corp");
            wg.addRelation({"controls", tstat_id, damp_id, {}});
        }
    }

    // AC Units
    wg.createEntity("ac-unit-1", "ac_unit", "bldg-surds-tower", {
        {"model", S("Carrier 48TC")}, {"capacity_btu", N(120000)}, {"mode", S("cool")},
        {"setpoint_c", N(14)}, {"current_power_w", N(8500)}, {"fan_speed", S("auto")},
        {"cop", N(3.5)}, {"status", S("running")}, {"supply_temp_c", N(14)}
    }, "surds-corp");
    wg.createEntity("ac-unit-2", "ac_unit", "bldg-surds-tower", {
        {"model", S("Carrier 48TC")}, {"capacity_btu", N(120000)}, {"mode", S("cool")},
        {"setpoint_c", N(14)}, {"current_power_w", N(7200)}, {"fan_speed", S("medium")},
        {"cop", N(3.5)}, {"status", S("running")}, {"supply_temp_c", N(14)}
    }, "surds-corp");

    wg.createEntity("chiller-1", "chiller", "bldg-surds-tower", {
        {"capacity_tons", N(100)}, {"cop", N(4.2)}, {"supply_temp_c", N(7)},
        {"return_temp_c", N(12)}, {"power_kw", N(85)}, {"status", S("running")}
    }, "surds-corp");

    for (auto& fs : floors)
        wg.addRelation({"feeds_into", "ac-unit-1", "ahu-" + fs.id, {}});

    // Principals
    Principal owner; owner.id = "surds-corp"; owner.label = "Surds Corporation (Owner)";
    owner.grants.push_back({.target="*", .target_type=Principal::TargetType::GLOBAL,
        .read_level=AccessLevel::ADMIN, .write_scope=MutateScope::STRUCTURAL});
    wg.addPrincipal(owner);

    Principal tenant; tenant.id = "floor-2-startup"; tenant.label = "Floor 2 Startup (Tenant)";
    tenant.grants.push_back({.target="floor", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::METADATA, .write_scope=MutateScope::DENY});
    tenant.grants.push_back({.target="room", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::SUMMARY, .write_scope=MutateScope::DENY});
    tenant.grants.push_back({.target="sensor", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::DETAILED, .write_scope=MutateScope::DENY});
    for (auto& rs : floors[1].rooms) {
        tenant.grants.push_back({.target=rs.id, .target_type=Principal::TargetType::ENTITY,
            .read_level=AccessLevel::FULL, .write_scope=MutateScope::EPHEMERAL});
    }
    tenant.grants.push_back({.target="floor-2", .target_type=Principal::TargetType::ENTITY,
        .read_level=AccessLevel::FULL, .write_scope=MutateScope::DENY});
    wg.addPrincipal(tenant);

    Principal maint; maint.id = "hvac-team"; maint.label = "HVAC Maintenance Team";
    maint.grants.push_back({.target="ac_unit", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::FULL, .write_scope=MutateScope::PERSISTENT});
    maint.grants.push_back({.target="air_handler", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::FULL, .write_scope=MutateScope::PERSISTENT});
    maint.grants.push_back({.target="hvac_duct", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::FULL, .write_scope=MutateScope::PERSISTENT});
    maint.grants.push_back({.target="chiller", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::FULL, .write_scope=MutateScope::PERSISTENT});
    maint.grants.push_back({.target="sensor", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::DETAILED, .write_scope=MutateScope::DENY});
    maint.grants.push_back({.target="room", .target_type=Principal::TargetType::SCHEMA,
        .read_level=AccessLevel::SUMMARY, .write_scope=MutateScope::DENY});
    wg.addPrincipal(maint);

    // ── Seed Automation Rules ──
#ifdef MODULE_AUTOMATION
    if (wg.rule_engine) {
        // Rule 1: Temperature → VAV Damper Control
        {
            AutomationRule r;
            r.id = "rule-temp-damper"; r.name = "Temperature → VAV Damper";
            r.description = "Adjusts VAV damper position based on temperature error from setpoint.";
            r.trigger = {"property_change", "room", "current_temp_c", ""};
            r.condition = "";
            r.script = R"(
local children = get_children(entity.id, "damper")
local error = entity.props.current_temp_c - entity.props.target_temp_c
local new_pos = clamp(50 + error * 10, 10, 100)
for _, child in ipairs(children) do
    set_property(child.id, "position_pct", new_pos)
end
)";
            r.category = "thermal";
            wg.rule_engine->addRule(r);
        }
        // Rule 2: Temperature Threshold → Alarm
        {
            AutomationRule r;
            r.id = "rule-temp-alarm"; r.name = "Temperature Alarm";
            r.description = "Emits threshold_exceeded event when temperature exceeds max_threshold.";
            r.trigger = {"threshold", "sensor", "reading", ""};
            r.condition = "entity.props.sensor_type == \"temperature\" and entity.props.max_threshold > 0 "
                          "and entity.props.reading > entity.props.max_threshold";
            r.script = R"(
emit_event("threshold_exceeded", entity.id,
    '{"sensor":"' .. entity.id .. '","type":"temperature","reading":' ..
    tostring(entity.props.reading) .. ',"threshold":' .. tostring(entity.props.max_threshold) .. '}')
local parent = get_parent(entity.id)
if parent then
    set_property(parent, "energy_mode", "override")
end
)";
            r.category = "safety"; r.cooldown_ms = 60000;
            wg.rule_engine->addRule(r);
        }
        // Rule 3: Motion → Light On
        {
            AutomationRule r;
            r.id = "rule-motion-light"; r.name = "Motion → Light On";
            r.description = "When motion detected, turns on linked light.";
            r.trigger = {"property_change", "sensor", "last_motion_ms", ""};
            r.condition = "entity.props.sensor_type == \"motion\" and entity.props.controls_light ~= \"\"";
            r.script = R"(
local light_id = entity.props.controls_light
local status = get_property(light_id, "status")
if status ~= "on" then
    set_property(light_id, "status", "on")
    set_property(light_id, "brightness_pct", 100)
    set_property(light_id, "on_since_ms", now_ms())
    emit_event("light_on", light_id, '{"trigger":"' .. entity.id .. '","reason":"motion"}')
end
)";
            r.category = "lighting";
            wg.rule_engine->addRule(r);
        }
        // Rule 4: No Motion → Light Off
        {
            AutomationRule r;
            r.id = "rule-motion-light-off"; r.name = "No Motion → Light Off";
            r.description = "Turns off lights after motion timeout.";
            r.trigger = {"periodic", "light", "*", ""};
            r.condition = "entity.props.auto_mode == \"motion\" and entity.props.status == \"on\"";
            r.script = R"(
local trigger_id = entity.props.triggered_by
if trigger_id == "" then return end
local last_motion = get_property(trigger_id, "last_motion_ms")
if last_motion == nil then return end
local off_delay = entity.props.off_delay_s
if off_delay < 1 then off_delay = 300 end
local elapsed = now_ms() - last_motion
if elapsed > off_delay * 1000 then
    set_property(entity.id, "status", "off")
    set_property(entity.id, "brightness_pct", 0)
    emit_event("light_off", entity.id, '{"reason":"no_motion_timeout"}')
end
)";
            r.category = "lighting";
            wg.rule_engine->addRule(r);
        }
        // Rule 5: CO2 → Ventilation
        {
            AutomationRule r;
            r.id = "rule-co2-ventilation"; r.name = "CO2 → Increase Ventilation";
            r.description = "Opens all dampers to 100% when CO2 exceeds 1000 ppm.";
            r.trigger = {"property_change", "room", "current_co2_ppm", ""};
            r.condition = "entity.props.current_co2_ppm > 1000";
            r.script = R"(
local children = get_children(entity.id, "damper")
for _, child in ipairs(children) do
    set_property(child.id, "position_pct", 100)
end
emit_event("co2_alert", entity.id,
    '{"co2_ppm":' .. tostring(entity.props.current_co2_ppm) .. ',"severity":"warning"}')
)";
            r.category = "ventilation"; r.cooldown_ms = 30000;
            wg.rule_engine->addRule(r);
        }
        // Rule 6: Unoccupied → Eco Mode
        {
            AutomationRule r;
            r.id = "rule-occupancy-eco"; r.name = "Unoccupied → Eco Mode";
            r.description = "Switches to eco mode when room becomes unoccupied.";
            r.trigger = {"property_change", "room", "current_occupancy", ""};
            r.condition = "entity.props.current_occupancy <= 0 and entity.props.energy_mode ~= \"eco\"";
            r.script = R"(
set_property(entity.id, "energy_mode", "eco")
set_property(entity.id, "target_temp_c", entity.props.target_temp_c + 3)
emit_event("eco_mode_activated", entity.id, '{"previous_mode":"' .. entity.props.energy_mode .. '"}')
)";
            r.category = "thermal";
            wg.rule_engine->addRule(r);
        }
        // Rule 7: Occupied → Normal Mode
        {
            AutomationRule r;
            r.id = "rule-occupancy-normal"; r.name = "Occupied → Normal Mode";
            r.description = "Restores normal mode when room becomes occupied.";
            r.trigger = {"property_change", "room", "current_occupancy", ""};
            r.condition = "entity.props.current_occupancy > 0 and entity.props.energy_mode == \"eco\"";
            r.script = R"(
set_property(entity.id, "energy_mode", "normal")
set_property(entity.id, "target_temp_c", entity.props.target_temp_c - 3)
emit_event("eco_mode_deactivated", entity.id, '{}')
)";
            r.category = "thermal";
            wg.rule_engine->addRule(r);
        }
    }
#endif

    // ── Seed Workflow Definitions ──
    {
        WorkflowDef wf;
        wf.id = "wf-comfort-recovery"; wf.label = "Comfort Recovery";
        wf.initial_step_id = "assess"; wf.terminal_step_id = "resolved";
        wf.steps = {
            {"assess", "Assessing Deviation", "", "", {{"temp_deviation > 5", "emergency", ""}, {"temp_deviation <= 5", "adjust", ""}}},
            {"emergency", "Emergency Override", "", "", {{"temp_within_range", "monitoring", ""}}},
            {"adjust", "Adjusting Setpoints", "", "", {{"temp_within_range", "monitoring", ""}}},
            {"monitoring", "Monitoring Recovery", "", "", {{"comfort_score > 80", "resolved", ""}, {"timeout_15min", "escalate", ""}}},
            {"escalate", "Escalated", "", "", {{"manual_resolve", "resolved", ""}}},
            {"resolved", "Resolved", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }
    {
        WorkflowDef wf;
        wf.id = "wf-filter-maintenance"; wf.label = "Filter Maintenance";
        wf.initial_step_id = "detected"; wf.terminal_step_id = "completed";
        wf.steps = {
            {"detected", "Filter Dirty Detected", "", "", {{"acknowledged", "scheduled", ""}}},
            {"scheduled", "Maintenance Scheduled", "", "", {{"work_started", "in_progress", ""}}},
            {"in_progress", "Replacing Filter", "", "", {{"filter_replaced", "verification", ""}}},
            {"verification", "Verifying Airflow", "", "", {{"airflow_normal", "completed", ""}}},
            {"completed", "Completed", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }

    printf("  HVAC Demo: %zu entities, %zu relations\n", wg.entity_cache.size(), wg.relation_list.size());
}

// ════════════════════════════════════════════════════════════════════════════════
// Thermal Simulation
// ════════════════════════════════════════════════════════════════════════════════

static float outside_temp = 32.0f;

inline void hvacSimulationTick(WorldGraph& wg, float dt_game_seconds) {
    auto rooms = wg.queryBySchema("room");
    for (auto* room : rooms) {
        float area = room->getProperty("area_sqm").asNumber();
        float height = room->getProperty("ceiling_height_m").asNumber();
        if (height < 1) height = 3;
        float r_value = room->getProperty("thermal_resistance").asNumber();
        if (r_value < 0.1) r_value = 2.5;
        float window_area = room->getProperty("window_area_sqm").asNumber();
        float temp = room->getProperty("current_temp_c").asNumber();
        float target = room->getProperty("target_temp_c").asNumber();
        float occupancy = room->getProperty("current_occupancy").asNumber();
        float humidity = room->getProperty("current_humidity").asNumber();
        float co2 = room->getProperty("current_co2_ppm").asNumber();

        float thermal_mass = area * height * 1.2f * 1005;
        float q_occupancy = occupancy * 120;
        float q_solar = window_area * 200 * 0.3f;
        float wall_area = 2 * (std::sqrt(area) * 4) * height;
        float q_conduction = (outside_temp - temp) / r_value * wall_area;

        float q_hvac = 0;
        auto dampers = wg.descendants(room->id, "damper");
        for (auto* damp : dampers) {
            float pos = damp->getProperty("position_pct").asNumber() / 100.0f;
            std::string duct_id = damp->getProperty("linked_duct_id").str_val;
            if (!duct_id.empty()) {
                auto* duct = wg.getEntity(duct_id);
                if (duct) {
                    float cfm = duct->getProperty("current_cfm").asNumber() * pos;
                    auto sources = wg.getSources(duct_id, "feeds_into");
                    float supply_temp = 14;
                    for (auto& src : sources) {
                        auto* ahu = wg.getEntity(src);
                        if (ahu && ahu->schema_id == "air_handler") {
                            supply_temp = ahu->getProperty("supply_temp_c").asNumber();
                            break;
                        }
                    }
                    q_hvac -= cfm * 1.08f * (temp - supply_temp) * 0.293f;
                }
            }
        }

        float q_total = q_occupancy + q_solar + q_conduction + q_hvac;
        float dT = q_total * dt_game_seconds / thermal_mass;
        temp += dT;
        temp = std::max(10.0f, std::min(40.0f, temp));

        float co2_add = occupancy * 0.04f * dt_game_seconds;
        float co2_remove = 0;
        for (auto* damp : dampers) {
            float pos = damp->getProperty("position_pct").asNumber() / 100.0f;
            co2_remove += pos * 0.02f * dt_game_seconds;
        }
        co2 = std::max(400.0f, co2 + co2_add - co2_remove);

        humidity += ((float)(rand() % 100 - 50) / 500.0f) * dt_game_seconds;
        humidity = std::max(20.0f, std::min(80.0f, humidity));

        float temp_dev = std::abs(temp - target);
        float comfort = std::max(0.0f, 100.0f - temp_dev * 10.0f - std::max(0.0f, (co2 - 800) * 0.05f));

        room->setProperty("current_temp_c", Value::number(temp));
        room->setProperty("current_humidity", Value::number(humidity));
        room->setProperty("current_co2_ppm", Value::number(co2));
        room->setProperty("comfort_score", Value::number(comfort));

        for (auto* sensor : wg.descendants(room->id, "sensor")) {
            std::string stype = sensor->getProperty("sensor_type").str_val;
            if (stype == "temperature") sensor->setProperty("reading", Value::number(temp));
            else if (stype == "humidity") sensor->setProperty("reading", Value::number(humidity));
            else if (stype == "co2") sensor->setProperty("reading", Value::number(co2));
            else if (stype == "occupancy") sensor->setProperty("reading", Value::number(occupancy));
        }

        wg.syncEntityToRedis(room->id);

#ifdef MODULE_AUTOMATION
        if (wg.rule_engine) {
            wg.rule_engine->evaluateRules(room->id, "property_change", "current_temp_c", wg);
            wg.rule_engine->evaluateRules(room->id, "property_change", "current_co2_ppm", wg);
            wg.rule_engine->evaluateRules(room->id, "property_change", "current_occupancy", wg);
            for (auto* sensor : wg.descendants(room->id, "sensor")) {
                wg.rule_engine->evaluateRules(sensor->id, "threshold", "reading", wg);
            }
        }
#endif
    }

    // Occupancy changes
    static int tick_counter = 0;
    if (++tick_counter % 10 == 0) {
        for (auto* room : rooms) {
            float occ = room->getProperty("current_occupancy").asNumber();
            float max_occ = room->getProperty("occupancy_max").asNumber();
            occ += (rand() % 3) - 1;
            occ = std::max(0.0f, std::min(max_occ, occ));
            room->setProperty("current_occupancy", Value::number(occ));
        }
    }

    // Motion sensors
    for (auto* room : rooms) {
        float occ = room->getProperty("current_occupancy").asNumber();
        auto motions = wg.descendants(room->id, "sensor");
        for (auto* ms : motions) {
            if (ms->getProperty("sensor_type").str_val != "motion") continue;
            if (occ >= 1) {
                ms->setProperty("reading", Value::number(1));
                ms->setProperty("last_motion_ms", Value::number((double)now_ms()));
            } else {
                ms->setProperty("reading", Value::number(0));
            }
            wg.syncEntityToRedis(ms->id);
#ifdef MODULE_AUTOMATION
            if (wg.rule_engine)
                wg.rule_engine->evaluateRules(ms->id, "property_change", "last_motion_ms", wg);
#endif
        }
    }

#ifdef MODULE_AUTOMATION
    if (wg.rule_engine)
        wg.rule_engine->evaluatePeriodicRules(wg);
#endif

    // AC unit power tracking
    auto ac_units = wg.queryBySchema("ac_unit");
    for (auto* ac : ac_units) {
        float power = ac->getProperty("current_power_w").asNumber();
        power += ((rand() % 100) - 50);
        power = std::max(5000.0f, std::min(12000.0f, power));
        ac->setProperty("current_power_w", Value::number(power));
        wg.syncEntityToRedis(ac->id);
    }
}

// ════════════════════════════════════════════════════════════════════════════════
// Routes
// ════════════════════════════════════════════════════════════════════════════════

inline void hvac_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/hvac/dashboard")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json dash;

        dash["floors"] = json::array();
        auto floors = wg.queryBySchema("floor");
        for (auto* floor : floors) {
            json fj = {{"id", floor->id}, {"label", floor->getProperty("label").str_val}, {"level", floor->getProperty("level").asNumber()}};
            auto rooms = wg.descendants(floor->id, "room");
            float avg_temp = 0, avg_comfort = 0, total_occ = 0;
            for (auto* r : rooms) {
                avg_temp += r->getProperty("current_temp_c").asNumber();
                avg_comfort += r->getProperty("comfort_score").asNumber();
                total_occ += r->getProperty("current_occupancy").asNumber();
            }
            if (!rooms.empty()) { avg_temp /= rooms.size(); avg_comfort /= rooms.size(); }
            fj["avg_temp_c"] = avg_temp; fj["avg_comfort"] = avg_comfort;
            fj["total_occupancy"] = total_occ; fj["room_count"] = rooms.size();
            dash["floors"].push_back(fj);
        }

        float total_power = 0;
        auto ac_units = wg.queryBySchema("ac_unit");
        for (auto* ac : ac_units) total_power += ac->getProperty("current_power_w").asNumber();
        auto chillers = wg.queryBySchema("chiller");
        for (auto* ch : chillers) total_power += ch->getProperty("power_kw").asNumber() * 1000;
        dash["total_power_w"] = total_power;
        dash["total_power_kw"] = total_power / 1000;

        int alert_count = 0;
        auto sensors = wg.queryBySchema("sensor");
        for (auto* s : sensors) {
            float r = s->getProperty("reading").asNumber();
            float mt = s->getProperty("max_threshold").asNumber();
            if (mt > 0 && r > mt) alert_count++;
        }
        dash["alert_count"] = alert_count;
        dash["outside_temp_c"] = outside_temp;

        return crow::response(200, dash.dump());
    });
}

inline void initHVACModule() {
    registerModule({
        "hvac", "HVAC Simulation",
        registerHVACSchemas,
        setupHVACDemo,
        hvac_register_routes,
        [](WorldGraph& wg, float dt) { hvacSimulationTick(wg, dt); },
        "page-hvac", "HVAC", "thermostat"
    });
}

#endif // MODULE_HVAC
