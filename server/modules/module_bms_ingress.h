// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: BMS INGRESS — Power meters, substations, utility meters
// Compile flag: -DMODULE_BMS_INGRESS
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_BMS_INGRESS

#include "core.h"

// ════════════════════════════════════════════════════════════════════════════════
// BMS Ingress Schema Registration
// ════════════════════════════════════════════════════════════════════════════════

inline void registerBMSSchemas(WorldGraph& wg) {
    auto S = ValueType::STRING;
    auto N = ValueType::NUMBER;

    wg.registerSchema(makeSchema("power_meter",
        {{"label",S},{"model",S},{"protocol",S},
         {"voltage_l1",N},{"voltage_l2",N},{"voltage_l3",N},
         {"voltage_l1_l2",N},{"voltage_l2_l3",N},{"voltage_l3_l1",N},
         {"current_l1",N},{"current_l2",N},{"current_l3",N},
         {"active_power_total",N},{"reactive_power_total",N},{"apparent_power_total",N},
         {"power_factor",N},{"frequency",N},
         {"energy_delivered_kwh",N},{"energy_received_kwh",N},
         {"thd_voltage_pct",N},{"thd_current_pct",N},
         {"status",S},{"last_read_ts",N}},
        {"spatial"}, {}));

    wg.registerSchema(makeSchema("substation",
        {{"label",S},{"voltage_kv",N},{"protocol",S},
         {"active_power_kw",N},{"reactive_power_kvar",N},
         {"voltage_a",N},{"voltage_b",N},{"voltage_c",N},
         {"current_a",N},{"current_b",N},{"current_c",N},
         {"frequency_hz",N},
         {"breaker_status",S},{"trip_status",S},{"earth_fault",S},
         {"status",S},{"last_read_ts",N}},
        {"spatial"}, {}));

    wg.registerSchema(makeSchema("utility_meter",
        {{"label",S},{"meter_type",S},{"protocol",S},
         {"volume_total",N},{"volume_flow",N},
         {"energy_total",N},{"power",N},
         {"flow_temperature_c",N},{"return_temperature_c",N},
         {"status",S},{"last_read_ts",N}},
        {"spatial"}, {}));

    wg.setSchemaVisual("power_meter", "/assets/icons/power_meter.svg");
    wg.setSchemaVisual("substation", "/assets/icons/substation.svg");
    wg.setSchemaVisual("utility_meter", "/assets/icons/utility_meter.svg");
}

// ════════════════════════════════════════════════════════════════════════════════
// BMS Demo Entities
// ════════════════════════════════════════════════════════════════════════════════

inline void setupBMSDemo(WorldGraph& wg) {
    auto N = [](double v) { return Value::number(v); };
    auto S = [](const std::string& s) { return Value::string(s); };

    // Power meters (Modbus TCP — SENTRON PAC series)
    wg.createEntity("meter-main-incomer", "power_meter", "bldg-surds-tower", {
        {"label", S("Main Incomer PAC3200")}, {"model", S("PAC3200")}, {"protocol", S("modbus")},
        {"voltage_l1", N(240.2)}, {"voltage_l2", N(239.8)}, {"voltage_l3", N(240.5)},
        {"voltage_l1_l2", N(415.1)}, {"voltage_l2_l3", N(414.8)}, {"voltage_l3_l1", N(415.3)},
        {"current_l1", N(125.4)}, {"current_l2", N(118.2)}, {"current_l3", N(121.7)},
        {"active_power_total", N(85.2)}, {"reactive_power_total", N(15.3)}, {"apparent_power_total", N(86.6)},
        {"power_factor", N(0.94)}, {"frequency", N(50.01)},
        {"energy_delivered_kwh", N(185432.5)}, {"energy_received_kwh", N(0)},
        {"thd_voltage_pct", N(2.1)}, {"thd_current_pct", N(5.3)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-modbus");

    wg.createEntity("meter-hvac-panel", "power_meter", "bldg-surds-tower", {
        {"label", S("HVAC Panel 7KM2200")}, {"model", S("7KM2200")}, {"protocol", S("modbus")},
        {"voltage_l1", N(239.5)}, {"voltage_l2", N(240.1)}, {"voltage_l3", N(239.9)},
        {"current_l1", N(45.2)}, {"current_l2", N(43.8)}, {"current_l3", N(44.5)},
        {"active_power_total", N(28.5)}, {"power_factor", N(0.91)}, {"frequency", N(50.0)},
        {"energy_delivered_kwh", N(62150.8)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-modbus");

    wg.createEntity("meter-lighting", "power_meter", "bldg-surds-tower", {
        {"label", S("Lighting Panel")}, {"model", S("PAC3200")}, {"protocol", S("modbus")},
        {"voltage_l1", N(240.0)},
        {"active_power_total", N(12.4)}, {"energy_delivered_kwh", N(28900.3)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-modbus");

    wg.createEntity("meter-server-ups", "power_meter", "bldg-surds-tower", {
        {"label", S("Server Room UPS")}, {"model", S("7KM2200")}, {"protocol", S("modbus")},
        {"voltage_l1", N(240.1)},
        {"active_power_total", N(18.7)}, {"power_factor", N(0.98)},
        {"energy_delivered_kwh", N(45200.1)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-modbus");

    // Substation (IEC 61850)
    wg.createEntity("sub-main-ht", "substation", "bldg-surds-tower", {
        {"label", S("Main HT Substation")}, {"voltage_kv", N(11)}, {"protocol", S("iec61850")},
        {"active_power_kw", N(450.2)}, {"reactive_power_kvar", N(82.5)},
        {"voltage_a", N(11050)}, {"voltage_b", N(10980)}, {"voltage_c", N(11020)},
        {"current_a", N(24.5)}, {"current_b", N(23.8)}, {"current_c", N(24.1)},
        {"frequency_hz", N(50.01)},
        {"breaker_status", S("closed")}, {"trip_status", S("normal")}, {"earth_fault", S("none")},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-iec61850");

    // Utility meters (M-Bus)
    wg.createEntity("util-water-main", "utility_meter", "bldg-surds-tower", {
        {"label", S("Main Water Meter")}, {"meter_type", S("water")}, {"protocol", S("mbus")},
        {"volume_total", N(5842.3)}, {"volume_flow", N(12.5)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-mbus");

    wg.createEntity("util-gas-main", "utility_meter", "bldg-surds-tower", {
        {"label", S("Gas Meter")}, {"meter_type", S("gas")}, {"protocol", S("mbus")},
        {"volume_total", N(2150.7)}, {"volume_flow", N(2.8)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-mbus");

    wg.createEntity("util-heat-main", "utility_meter", "bldg-surds-tower", {
        {"label", S("Heat Meter")}, {"meter_type", S("heat")}, {"protocol", S("mbus")},
        {"volume_total", N(1200.5)}, {"volume_flow", N(1.2)},
        {"energy_total", N(85000.2)}, {"power", N(25.3)},
        {"flow_temperature_c", N(7.2)}, {"return_temperature_c", N(12.5)},
        {"status", S("online")}, {"last_read_ts", N(0)}
    }, "ingress-mbus");

    // Register ingress principals
    { Principal p; p.id = "ingress-modbus"; p.label = "Modbus TCP Ingress"; wg.principals[p.id] = p; }
    { Principal p; p.id = "ingress-iec61850"; p.label = "IEC 61850 Ingress"; wg.principals[p.id] = p; }
    { Principal p; p.id = "ingress-mbus"; p.label = "M-Bus Ingress"; wg.principals[p.id] = p; }
    { Principal p; p.id = "ingress-bacnet"; p.label = "BACnet Ingress"; wg.principals[p.id] = p; }
}

// ════════════════════════════════════════════════════════════════════════════════
// BMS Meter Simulation (for demo without real ingress drivers)
// ════════════════════════════════════════════════════════════════════════════════

inline void bmsSimulationTick(WorldGraph& wg, float dt) {
    static int bms_tick = 0;
    bms_tick++;
    float bw = sin(bms_tick * 0.05f);
    float bn = sin(bms_tick * 0.83f) * 0.02f;

    // Power meters — simulate 3-phase electrical values
    auto pmeters = wg.queryBySchema("power_meter");
    for (auto* pm : pmeters) {
        float base_v = 240.0f, base_i = 45.0f, base_p = 25.0f;
        if (pm->id.find("main") != std::string::npos) { base_i = 125; base_p = 85; }
        if (pm->id.find("server") != std::string::npos) { base_p = 18; base_i = 28; }

        pm->setProperty("voltage_l1", Value::number(base_v + bw * 5 + bn * 3));
        pm->setProperty("voltage_l2", Value::number(base_v - 0.4f + bw * 4.5f + bn * 2));
        pm->setProperty("voltage_l3", Value::number(base_v + 0.5f + bw * 5.2f + bn * 2.5f));
        pm->setProperty("current_l1", Value::number(std::max(0.0f, base_i + bw * base_i * 0.15f + bn * 5)));
        pm->setProperty("active_power_total", Value::number(std::max(0.0f, base_p + bw * base_p * 0.1f)));
        pm->setProperty("power_factor", Value::number(std::max(0.0f, std::min(1.0f, 0.93f + bw * 0.03f))));
        pm->setProperty("frequency", Value::number(50.0f + bn * 0.1f));
        float prev_e = pm->getProperty("energy_delivered_kwh").asNumber();
        pm->setProperty("energy_delivered_kwh", Value::number(prev_e + 0.5f));
        wg.syncEntityToRedis(pm->id);
    }

    // Substation
    auto substations = wg.queryBySchema("substation");
    for (auto* sub : substations) {
        sub->setProperty("active_power_kw", Value::number(std::max(0.0f, 450.0f + bw * 80)));
        sub->setProperty("reactive_power_kvar", Value::number(std::max(0.0f, 82.0f + bw * 20)));
        sub->setProperty("voltage_a", Value::number(11000 + bw * 150));
        sub->setProperty("voltage_b", Value::number(10980 + bw * 140));
        sub->setProperty("voltage_c", Value::number(11020 + bw * 160));
        sub->setProperty("frequency_hz", Value::number(50.0f + bn * 0.05f));
        wg.syncEntityToRedis(sub->id);
    }

    // Utility meters
    auto umeters = wg.queryBySchema("utility_meter");
    for (auto* um : umeters) {
        std::string mtype = um->getProperty("meter_type").str_val;
        float prev_vol = um->getProperty("volume_total").asNumber();
        if (mtype == "water") {
            um->setProperty("volume_total", Value::number(prev_vol + 0.02f));
            um->setProperty("volume_flow", Value::number(std::max(0.0f, 12.0f + bw * 6)));
        } else if (mtype == "gas") {
            um->setProperty("volume_total", Value::number(prev_vol + 0.005f));
            um->setProperty("volume_flow", Value::number(std::max(0.0f, 2.5f + bw * 1.2f)));
        } else { // heat
            um->setProperty("volume_total", Value::number(prev_vol + 0.01f));
            um->setProperty("volume_flow", Value::number(std::max(0.0f, 1.2f + bw * 0.5f)));
            float prev_e = um->getProperty("energy_total").asNumber();
            um->setProperty("energy_total", Value::number(prev_e + 0.1f));
            um->setProperty("power", Value::number(std::max(0.0f, 25.0f + bw * 10)));
            um->setProperty("flow_temperature_c", Value::number(7.0f + bw * 1.5f));
            um->setProperty("return_temperature_c", Value::number(12.0f + bw * 1.5f));
        }
        wg.syncEntityToRedis(um->id);
    }
}

// ════════════════════════════════════════════════════════════════════════════════
// Routes
// ════════════════════════════════════════════════════════════════════════════════

inline void bms_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/ingress/meters")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json result;

        // Power meters (Modbus)
        json meters = json::array();
        auto pm = wg.queryBySchema("power_meter");
        for (auto* e : pm) {
            json mj;
            mj["id"] = e->id;
            mj["label"] = e->getProperty("label").str_val;
            mj["model"] = e->getProperty("model").str_val;
            mj["protocol"] = e->getProperty("protocol").str_val;
            mj["active_power_total"] = e->getProperty("active_power_total").asNumber();
            mj["voltage_l1"] = e->getProperty("voltage_l1").asNumber();
            mj["current_l1"] = e->getProperty("current_l1").asNumber();
            mj["power_factor"] = e->getProperty("power_factor").asNumber();
            mj["frequency"] = e->getProperty("frequency").asNumber();
            mj["energy_delivered_kwh"] = e->getProperty("energy_delivered_kwh").asNumber();
            mj["status"] = e->getProperty("status").str_val;
            meters.push_back(mj);
        }
        result["power_meters"] = meters;

        // Substations (IEC 61850)
        json subs = json::array();
        auto ss = wg.queryBySchema("substation");
        for (auto* e : ss) {
            json sj;
            sj["id"] = e->id;
            sj["label"] = e->getProperty("label").str_val;
            sj["voltage_kv"] = e->getProperty("voltage_kv").asNumber();
            sj["active_power_kw"] = e->getProperty("active_power_kw").asNumber();
            sj["breaker_status"] = e->getProperty("breaker_status").str_val;
            sj["trip_status"] = e->getProperty("trip_status").str_val;
            sj["earth_fault"] = e->getProperty("earth_fault").str_val;
            sj["status"] = e->getProperty("status").str_val;
            subs.push_back(sj);
        }
        result["substations"] = subs;

        // Utility meters (M-Bus)
        json utils = json::array();
        auto um = wg.queryBySchema("utility_meter");
        for (auto* e : um) {
            json uj;
            uj["id"] = e->id;
            uj["label"] = e->getProperty("label").str_val;
            uj["meter_type"] = e->getProperty("meter_type").str_val;
            uj["volume_total"] = e->getProperty("volume_total").asNumber();
            uj["volume_flow"] = e->getProperty("volume_flow").asNumber();
            uj["energy_total"] = e->getProperty("energy_total").asNumber();
            uj["status"] = e->getProperty("status").str_val;
            utils.push_back(uj);
        }
        result["utility_meters"] = utils;

        auto resp = crow::response(200, result.dump());
        resp.set_header("Content-Type", "application/json");
        resp.set_header("Access-Control-Allow-Origin", "*");
        return resp;
    });
}

inline void initBMSIngressModule() {
    registerModule({
        "bms_ingress", "BMS Ingress",
        registerBMSSchemas,
        setupBMSDemo,
        bms_register_routes,
        [](WorldGraph& wg, float dt) { bmsSimulationTick(wg, dt); },
        "page-bms", "BMS Ingress", "meter"
    });
}

#endif // MODULE_BMS_INGRESS
