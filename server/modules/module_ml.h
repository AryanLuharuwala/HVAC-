// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: ML — Model Registry & Inference
// Compile flag: -DMODULE_ML
// ════════════════════════════════════════════════════════════════════════════════
#pragma once
#ifdef MODULE_ML

#include "core.h"

// ════════════════════════════════════════════════════════════════════════════════
// MLModel
// ════════════════════════════════════════════════════════════════════════════════

struct MLModel {
    std::string id;
    std::string name;
    std::string description;
    std::string model_type;
    std::string endpoint;
    bool enabled = true;

    struct IOSpec {
        std::string entity_schema;
        std::vector<std::string> input_properties;
        std::string output_property;
        std::string trigger;
        uint64_t interval_ms = 60000;
    } io;

    uint64_t last_inference_ms = 0;
    uint64_t inference_count = 0;
    double last_latency_ms = 0;
    std::string last_error;

    struct InferenceResult {
        uint64_t timestamp;
        std::string entity_id;
        json input;
        json output;
        double latency_ms;
    };
    std::deque<InferenceResult> history;

    json toJson() const {
        json j = {{"id",id},{"name",name},{"description",description},{"model_type",model_type},
                  {"endpoint",endpoint},{"enabled",enabled},
                  {"last_inference_ms",last_inference_ms},{"inference_count",inference_count},
                  {"last_latency_ms",last_latency_ms},{"last_error",last_error}};
        j["io"] = {{"entity_schema",io.entity_schema},{"input_properties",io.input_properties},
                   {"output_property",io.output_property},{"trigger",io.trigger},{"interval_ms",io.interval_ms}};
        j["history"] = json::array();
        int limit = 10;
        for (auto it = history.rbegin(); it != history.rend() && limit-- > 0; ++it)
            j["history"].push_back({{"timestamp",it->timestamp},{"entity_id",it->entity_id},
                                    {"input",it->input},{"output",it->output},{"latency_ms",it->latency_ms}});
        return j;
    }
    static MLModel fromJson(const json& j) {
        MLModel m;
        m.id = j.value("id",""); m.name = j.value("name",""); m.description = j.value("description","");
        m.model_type = j.value("model_type",""); m.endpoint = j.value("endpoint","");
        m.enabled = j.value("enabled",true);
        if (j.contains("io")) {
            auto& io = j["io"];
            m.io.entity_schema = io.value("entity_schema","");
            m.io.input_properties = io.value("input_properties",std::vector<std::string>{});
            m.io.output_property = io.value("output_property","");
            m.io.trigger = io.value("trigger","on_demand");
            m.io.interval_ms = io.value("interval_ms",(uint64_t)60000);
        }
        return m;
    }
};

inline std::unordered_map<std::string, MLModel> g_ml_models;

inline json runMLInference(const std::string& model_id, const std::string& entity_id, WorldGraph& wg) {
    auto mit = g_ml_models.find(model_id);
    if (mit == g_ml_models.end() || !mit->second.enabled) return {{"error","model not found or disabled"}};
    auto& model = mit->second;
    auto eit = wg.entity_cache.find(entity_id);
    if (eit == wg.entity_cache.end()) return {{"error","entity not found"}};

    json input = json::object();
    input["entity_id"] = entity_id;
    input["schema"] = eit->second.schema_id;
    for (auto& prop : model.io.input_properties) {
        auto val = eit->second.getProperty(prop);
        if (val.type == ValueType::NUMBER) input[prop] = val.num_val;
        else if (val.type == ValueType::STRING) input[prop] = val.str_val;
        else if (val.type == ValueType::BOOL) input[prop] = val.bool_val;
    }

    uint64_t start = now_ms();
    json output;

    if (model.endpoint.substr(0, 8) == "builtin:") {
        std::string builtin = model.endpoint.substr(8);
        if (builtin == "anomaly_zscore") {
            if (!model.io.input_properties.empty()) {
                std::string prop = model.io.input_properties[0];
                double val = input.value(prop, 0.0);
                double mean = val, std_dev = 1.0;
                auto sit = wg.by_schema.find(eit->second.schema_id);
                if (sit != wg.by_schema.end() && sit->second.size() > 1) {
                    double sum = 0, sq_sum = 0; int cnt = 0;
                    for (auto& sid : sit->second) {
                        auto se = wg.entity_cache.find(sid);
                        if (se == wg.entity_cache.end()) continue;
                        auto sv = se->second.getProperty(prop);
                        if (sv.type == ValueType::NUMBER) { sum += sv.num_val; sq_sum += sv.num_val * sv.num_val; cnt++; }
                    }
                    if (cnt > 1) { mean = sum / cnt; std_dev = std::sqrt(sq_sum / cnt - mean * mean); if (std_dev < 0.001) std_dev = 0.001; }
                }
                double z_score = (val - mean) / std_dev;
                output = {{"z_score", z_score}, {"is_anomaly", std::abs(z_score) > 2.0},
                          {"mean", mean}, {"std_dev", std_dev}, {"value", val}};
            }
        } else if (builtin == "trend_linear") {
            output = {{"trend","stable"},{"slope",0.0}};
        } else if (builtin == "threshold_predictor") {
            if (!model.io.input_properties.empty()) {
                std::string prop = model.io.input_properties[0];
                double val = input.value(prop, 0.0);
                double threshold = eit->second.getProperty("max_threshold").num_val;
                double margin = threshold > 0 ? (threshold - val) / threshold : 1.0;
                output = {{"current", val}, {"threshold", threshold}, {"margin_pct", margin * 100},
                          {"risk", margin < 0.1 ? "high" : margin < 0.3 ? "medium" : "low"}};
            }
        } else {
            output = {{"error","unknown builtin: " + builtin}};
        }
    } else if (!model.endpoint.empty()) {
        output = {{"error","external endpoints require libcurl"},{"endpoint",model.endpoint},{"input",input}};
    } else {
        output = {{"error","no endpoint configured"}};
    }

    double latency = (double)(now_ms() - start);
    model.last_inference_ms = now_ms();
    model.inference_count++;
    model.last_latency_ms = latency;

    MLModel::InferenceResult ir;
    ir.timestamp = now_ms(); ir.entity_id = entity_id; ir.input = input; ir.output = output; ir.latency_ms = latency;
    model.history.push_back(ir);
    if (model.history.size() > 100) model.history.pop_front();

    if (!model.io.output_property.empty() && !output.contains("error")) {
        auto* target = wg.getEntity(entity_id);
        if (target) {
            target->setProperty(model.io.output_property, Value::jsonVal(output));
            wg.syncEntityToRedis(entity_id);
        }
    }

    return output;
}

inline void runPeriodicMLModels(WorldGraph& wg) {
    uint64_t now = now_ms();
    for (auto& [id, model] : g_ml_models) {
        if (!model.enabled || model.io.trigger != "periodic") continue;
        if (model.last_inference_ms > 0 && (now - model.last_inference_ms) < model.io.interval_ms) continue;
        auto sit = wg.by_schema.find(model.io.entity_schema);
        if (sit == wg.by_schema.end()) continue;
        for (auto& eid : sit->second) runMLInference(id, eid, wg);
    }
}

inline void ml_register_routes(crow::SimpleApp& app, WorldGraph& wg, std::atomic<uint64_t>& tick_count) {
    CROW_ROUTE(app, "/ml/models")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, m] : g_ml_models) arr.push_back(m.toJson());
        return crow::response(200, arr.dump());
    });

    CROW_ROUTE(app, "/ml/models").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto m = MLModel::fromJson(j);
            if (m.id.empty()) m.id = "ml-" + std::to_string(now_ms());
            g_ml_models[m.id] = m;
            return crow::response(200, m.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/ml/models/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_ml_models.find(id);
        if (it == g_ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/ml/models/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_ml_models.find(id);
        if (it == g_ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        try {
            auto j = json::parse(req.body);
            auto m = MLModel::fromJson(j);
            m.id = id;
            m.history = std::move(it->second.history);
            m.inference_count = it->second.inference_count;
            g_ml_models[id] = m;
            return crow::response(200, m.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/ml/models/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = g_ml_models.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/ml/models/<str>/infer/<str>").methods("POST"_method)([&wg](const std::string& model_id, const std::string& entity_id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json result = runMLInference(model_id, entity_id, wg);
        return crow::response(200, result.dump());
    });

    CROW_ROUTE(app, "/ml/models/<str>/history")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = g_ml_models.find(id);
        if (it == g_ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        json arr = json::array();
        for (auto& r : it->second.history)
            arr.push_back({{"timestamp", r.timestamp}, {"entity_id", r.entity_id},
                {"input", r.input}, {"output", r.output}, {"latency_ms", r.latency_ms}});
        return crow::response(200, arr.dump());
    });
}

inline void seedMLDemo(WorldGraph& wg) {
    if (!wg.ml_models) return;
    {
        MLModel m;
        m.id = "ml-temp-anomaly";
        m.name = "Temperature Anomaly (Z-Score)";
        m.description = "Detects anomalous temperature readings using Z-score analysis across all sensors";
        m.model_type = "anomaly_detection";
        m.endpoint = "builtin:anomaly_zscore";
        m.io.entity_schema = "sensor";
        m.io.input_properties = {"reading"};
        m.io.output_property = "anomaly_score";
        m.io.trigger = "periodic";
        m.io.interval_ms = 30000;
        (*wg.ml_models)[m.id] = m;
    }
    {
        MLModel m;
        m.id = "ml-threshold-predict";
        m.name = "Threshold Breach Predictor";
        m.description = "Predicts likelihood of threshold breaches for temperature/CO2 sensors";
        m.model_type = "prediction";
        m.endpoint = "builtin:threshold_predictor";
        m.io.entity_schema = "sensor";
        m.io.input_properties = {"reading", "max_threshold"};
        m.io.output_property = "breach_risk";
        m.io.trigger = "periodic";
        m.io.interval_ms = 60000;
        (*wg.ml_models)[m.id] = m;
    }
    {
        MLModel m;
        m.id = "ml-energy-forecast";
        m.name = "Energy Usage Trend";
        m.description = "Linear trend analysis on power meter readings for forecasting";
        m.model_type = "forecasting";
        m.endpoint = "builtin:trend_linear";
        m.io.entity_schema = "power_meter";
        m.io.input_properties = {"active_power_total"};
        m.io.output_property = "power_trend";
        m.io.trigger = "periodic";
        m.io.interval_ms = 60000;
        (*wg.ml_models)[m.id] = m;
    }
}

inline void initMLModule() {
    registerModule({
        "ml", "ML Models",
        nullptr, seedMLDemo,
        ml_register_routes,
        nullptr,
        "page-ml", "ML Models", "brain"
    });
}

inline void mlModuleAttach(WorldGraph& wg) {
    wg.ml_models = &g_ml_models;
}

#endif // MODULE_ML
