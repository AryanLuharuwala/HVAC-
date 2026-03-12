// ════════════════════════════════════════════════════════════════════════════════
// Surds Platform Server
// ════════════════════════════════════════════════════════════════════════════════
//
// Bridges world_model.cpp (entity engine) with geographic/spatial data.
// Everything is an entity in WorldGraph: buildings, floors, sensors, people,
// devices, vehicles, ships. OSM provides the map base layer.
//
// The GUI lets users:
//   - View entities on a real map (satellite/terrain/street)
//   - Draw arrows to create relations and workflows
//   - Use natural language prompts to generate workflows via LLM
//
// Build: g++ -std=c++17 -O2 -I../deps/crow/include -I../deps/asio/include
//        -DASIO_STANDALONE -DCROW_USE_BOOST=0
//        -o platform_server platform_server.cpp -lpthread
// Run:   ./platform_server
// Open:  http://localhost:9090

#include "world_model.cpp"

#ifndef ASIO_STANDALONE
#define ASIO_STANDALONE
#endif
#include <crow.h>
#include <thread>
#include <atomic>
#include <fstream>
#include <sstream>
#include <cmath>
#include <filesystem>

// ════════════════════════════════════════════════════════════════════════════════
// §P0  PERFORMANCE PROFILER
// ════════════════════════════════════════════════════════════════════════════════
//
// Lightweight lock-free-ish profiler. Each named region accumulates:
//   - call count
//   - total time (µs)
//   - min / max / last call time
//   - running average
//
// Usage:
//   PROFILE_SCOPE("route:/state")  — times until scope exit
//   auto t = Profiler::begin("my_op"); ... Profiler::end("my_op", t);

struct PerfSample {
    std::atomic<uint64_t> calls{0};
    std::atomic<uint64_t> total_us{0};
    std::atomic<uint64_t> min_us{UINT64_MAX};
    std::atomic<uint64_t> max_us{0};
    std::atomic<uint64_t> last_us{0};
};

class Profiler {
public:
    static Profiler& instance() {
        static Profiler p;
        return p;
    }

    using Clock = std::chrono::high_resolution_clock;
    using TimePoint = Clock::time_point;

    static TimePoint begin() { return Clock::now(); }

    static void end(const std::string& name, TimePoint start) {
        auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
            Clock::now() - start).count();
        auto& s = instance().getSample(name);
        s.calls.fetch_add(1, std::memory_order_relaxed);
        s.total_us.fetch_add(elapsed, std::memory_order_relaxed);
        s.last_us.store(elapsed, std::memory_order_relaxed);

        // Relaxed min/max (approximate under contention, fine for profiling)
        uint64_t old_min = s.min_us.load(std::memory_order_relaxed);
        while (static_cast<uint64_t>(elapsed) < old_min &&
               !s.min_us.compare_exchange_weak(old_min, elapsed, std::memory_order_relaxed));
        uint64_t old_max = s.max_us.load(std::memory_order_relaxed);
        while (static_cast<uint64_t>(elapsed) > old_max &&
               !s.max_us.compare_exchange_weak(old_max, elapsed, std::memory_order_relaxed));
    }

    PerfSample& getSample(const std::string& name) {
        std::lock_guard<std::mutex> lock(mtx_);
        return samples_[name];
    }

    json toJson() const {
        std::lock_guard<std::mutex> lock(mtx_);
        json j = json::object();
        for (auto& [name, s] : samples_) {
            uint64_t calls = s.calls.load(std::memory_order_relaxed);
            uint64_t total = s.total_us.load(std::memory_order_relaxed);
            uint64_t mn = s.min_us.load(std::memory_order_relaxed);
            uint64_t mx = s.max_us.load(std::memory_order_relaxed);
            uint64_t last = s.last_us.load(std::memory_order_relaxed);
            if (calls == 0) continue;
            j[name] = {
                {"calls", calls},
                {"total_us", total},
                {"avg_us", total / calls},
                {"min_us", mn == UINT64_MAX ? 0 : mn},
                {"max_us", mx},
                {"last_us", last},
                {"total_ms", total / 1000.0},
                {"avg_ms", total / (calls * 1000.0)},
            };
        }
        return j;
    }

    void reset() {
        std::lock_guard<std::mutex> lock(mtx_);
        samples_.clear();
    }

    // Print a summary table to stderr
    void printSummary() const {
        std::lock_guard<std::mutex> lock(mtx_);
        if (samples_.empty()) return;

        // Sort by total time descending
        std::vector<std::pair<std::string, const PerfSample*>> sorted;
        for (auto& [name, s] : samples_)
            if (s.calls.load(std::memory_order_relaxed) > 0)
                sorted.push_back({name, &s});
        std::sort(sorted.begin(), sorted.end(), [](auto& a, auto& b){
            return a.second->total_us.load(std::memory_order_relaxed) >
                   b.second->total_us.load(std::memory_order_relaxed);
        });

        fprintf(stderr, "\n┌─────────────────────────────────────────────────────────────────────────────┐\n");
        fprintf(stderr, "│ %-30s %8s %10s %10s %10s │\n", "REGION", "CALLS", "TOTAL(ms)", "AVG(µs)", "MAX(µs)");
        fprintf(stderr, "├─────────────────────────────────────────────────────────────────────────────┤\n");
        for (auto& [name, s] : sorted) {
            uint64_t calls = s->calls.load(); uint64_t total = s->total_us.load();
            uint64_t mx = s->max_us.load();
            fprintf(stderr, "│ %-30s %8lu %10.1f %10lu %10lu │\n",
                name.substr(0, 30).c_str(), (unsigned long)calls,
                total / 1000.0, calls ? (unsigned long)(total/calls) : 0UL, (unsigned long)mx);
        }
        fprintf(stderr, "└─────────────────────────────────────────────────────────────────────────────┘\n");
    }

private:
    mutable std::mutex mtx_;
    std::unordered_map<std::string, PerfSample> samples_;
};

// RAII scope timer
struct ProfileScope {
    std::string name;
    Profiler::TimePoint start;
    ProfileScope(const char* n) : name(n), start(Profiler::begin()) {}
    ProfileScope(const std::string& n) : name(n), start(Profiler::begin()) {}
    ~ProfileScope() { Profiler::end(name, start); }
};

#define PROFILE_SCOPE(name) ProfileScope _ps_##__LINE__(name)
#define PROFILE_BEGIN(name) auto _pt_##name = Profiler::begin()
#define PROFILE_END(name)   Profiler::end(#name, _pt_##name)

// ════════════════════════════════════════════════════════════════════════════════
// §P1  GEO UTILITIES (lightweight, no Eigen/PCL dependency)
// ════════════════════════════════════════════════════════════════════════════════

constexpr double WGS84_A  = 6378137.0;
constexpr double WGS84_F  = 1.0 / 298.257223563;
constexpr double WGS84_B  = WGS84_A * (1.0 - WGS84_F);
constexpr double WGS84_E2 = 1.0 - (WGS84_B * WGS84_B) / (WGS84_A * WGS84_A);

struct WGS84 { double lat, lon, alt; };

struct GeoAnchor {
    WGS84 origin;
    double sin_lat, cos_lat, sin_lon, cos_lon;

    static GeoAnchor from(double lat, double lon, double alt = 0) {
        GeoAnchor a;
        a.origin = {lat, lon, alt};
        double rlat = lat * M_PI / 180.0, rlon = lon * M_PI / 180.0;
        a.sin_lat = std::sin(rlat); a.cos_lat = std::cos(rlat);
        a.sin_lon = std::sin(rlon); a.cos_lon = std::cos(rlon);
        return a;
    }

    // WGS84 → local ENU (meters east, north, up from anchor)
    Vec3f toENU(double lat, double lon, double alt = 0) const {
        double dlat = (lat - origin.lat) * M_PI / 180.0;
        double dlon = (lon - origin.lon) * M_PI / 180.0;
        double N = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);
        float east  = static_cast<float>(dlon * (N + alt) * cos_lat);
        float north = static_cast<float>(dlat * (N * (1.0 - WGS84_E2) + alt));
        float up    = static_cast<float>(alt - origin.alt);
        return {east, north, up};
    }

    // Local ENU → WGS84
    WGS84 toWGS84(const Vec3f& enu) const {
        double N = WGS84_A / std::sqrt(1.0 - WGS84_E2 * sin_lat * sin_lat);
        double dlat = enu.y / (N * (1.0 - WGS84_E2) + origin.alt);
        double dlon = enu.x / ((N + origin.alt) * cos_lat);
        return {
            origin.lat + dlat * 180.0 / M_PI,
            origin.lon + dlon * 180.0 / M_PI,
            origin.alt + enu.z
        };
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §P2  OSM TYPES (lightweight version for the platform)
// ════════════════════════════════════════════════════════════════════════════════

struct OSMNode {
    int64_t id;
    double lat, lon;
    std::unordered_map<std::string, std::string> tags;
    Vec3f enu{0, 0, 0};  // projected ENU position relative to tile anchor
};

struct OSMWay {
    int64_t id;
    std::vector<int64_t> node_refs;
    std::unordered_map<std::string, std::string> tags;
    std::string feature; // "building", "road", "water", etc.
    float height = 10.0f;
    int levels = 0;
};

struct OSMTile {
    std::string id;
    double south, west, north, east;
    GeoAnchor anchor;
    std::unordered_map<int64_t, OSMNode> nodes;
    std::unordered_map<int64_t, OSMWay> ways;
    bool loaded = false;
};

std::string classifyOSMTags(const std::unordered_map<std::string, std::string>& tags) {
    if (tags.count("building")) return "building";
    if (tags.count("highway")) {
        auto& v = tags.at("highway");
        if (v == "footway" || v == "path" || v == "pedestrian" || v == "cycleway")
            return "footpath";
        return "road";
    }
    if (tags.count("waterway")) return "water";
    if (tags.count("landuse")) return "landuse";
    if (tags.count("natural")) return "natural";
    if (tags.count("amenity")) return "amenity";
    if (tags.count("shop")) return "shop";
    if (tags.count("railway")) return "railway";
    return "other";
}

void parseOverpassJSON(const json& data, OSMTile& tile) {
    if (!data.contains("elements")) return;
    for (auto& elem : data["elements"]) {
        std::string type = elem["type"];
        if (type == "node") {
            OSMNode n;
            n.id = elem["id"].get<int64_t>();
            n.lat = elem["lat"].get<double>();
            n.lon = elem["lon"].get<double>();
            if (elem.contains("tags"))
                for (auto& [k, v] : elem["tags"].items())
                    n.tags[k] = v.get<std::string>();
            tile.nodes[n.id] = std::move(n);
        } else if (type == "way") {
            OSMWay w;
            w.id = elem["id"].get<int64_t>();
            if (elem.contains("nodes"))
                w.node_refs = elem["nodes"].get<std::vector<int64_t>>();
            if (elem.contains("tags"))
                for (auto& [k, v] : elem["tags"].items())
                    w.tags[k] = v.get<std::string>();
            w.feature = classifyOSMTags(w.tags);
            if (w.feature == "building") {
                if (w.tags.count("height"))
                    try { w.height = std::stof(w.tags.at("height")); } catch (...) {}
                else if (w.tags.count("building:levels"))
                    try { w.levels = std::stoi(w.tags.at("building:levels")); w.height = w.levels * 3.0f; } catch (...) {}
            }
            tile.ways[w.id] = std::move(w);
        }
    }
}

std::string buildOverpassQuery(double south, double west, double north, double east) {
    std::ostringstream q;
    q << std::fixed << "[out:json][timeout:30];("
      << "way[\"building\"](" << south << "," << west << "," << north << "," << east << ");"
      << "way[\"highway\"]("  << south << "," << west << "," << north << "," << east << ");"
      << "way[\"waterway\"](" << south << "," << west << "," << north << "," << east << ");"
      << "way[\"landuse\"]("  << south << "," << west << "," << north << "," << east << ");"
      << "way[\"natural\"]("  << south << "," << west << "," << north << "," << east << ");"
      << "way[\"amenity\"]("  << south << "," << west << "," << north << "," << east << ");"
      << "way[\"leisure\"]("  << south << "," << west << "," << north << "," << east << ");"
      << "node[\"amenity\"](" << south << "," << west << "," << north << "," << east << ");"
      << "node[\"shop\"]("    << south << "," << west << "," << north << "," << east << ");"
      << ");out body;>;out skel qt;";
    return q.str();
}

// ════════════════════════════════════════════════════════════════════════════════
// §P3  WORLD GRAPH SCHEMA SETUP — register all entity types
// ════════════════════════════════════════════════════════════════════════════════

// Helper: build a Schema from name + list of {property_name, type}
Schema makeSchema(const std::string& id,
                  const std::vector<std::pair<std::string, ValueType>>& props,
                  const std::vector<std::string>& traits = {}) {
    Schema s;
    s.id = id;
    s.label = id;
    s.traits = traits;
    for (auto& [name, type] : props) {
        PropertyDef pd;
        pd.name = name;
        pd.type = type;
        s.properties.push_back(pd);
    }
    return s;
}

// Shorthand
constexpr ValueType S = ValueType::STRING;
constexpr ValueType N = ValueType::NUMBER;
constexpr ValueType B = ValueType::BOOL;

// ── Schema visual metadata (icons/models — stored outside world_model.cpp) ──
struct SchemaVisualMeta {
    std::string icon_url;
    std::string model_url;
};
std::unordered_map<std::string, SchemaVisualMeta> schema_visuals;

// ── Haul routes / paths ───────────────────────────────────────────────────────
struct HaulRoute {
    std::string id, name, color;
    std::vector<std::array<double, 2>> waypoints;
    json toJson() const {
        json j = {{"id", id}, {"name", name}, {"color", color}};
        json wps = json::array();
        for (auto& wp : waypoints) wps.push_back({wp[0], wp[1]});
        j["waypoints"] = wps;
        return j;
    }
    static HaulRoute fromJson(const json& j) {
        HaulRoute r;
        r.id    = j.value("id",    "route-" + std::to_string(rand()));
        r.name  = j.value("name",  r.id);
        r.color = j.value("color", "#f97316");
        if (j.contains("waypoints"))
            for (auto& wp : j["waypoints"])
                r.waypoints.push_back({wp[0].get<double>(), wp[1].get<double>()});
        return r;
    }
};
std::unordered_map<std::string, HaulRoute> haul_routes;

void registerPlatformSchemas(WorldGraph& wg) {
    PROFILE_SCOPE("init:register_schemas");

    // ── Geographic hierarchy ─────────────────────────────────────────
    wg.registerSchema(makeSchema("country", {{"name",S},{"iso_code",S}}));
    wg.registerSchema(makeSchema("state", {{"name",S}}));
    wg.registerSchema(makeSchema("city", {{"name",S},{"lat",N},{"lon",N}}));
    wg.registerSchema(makeSchema("site", {{"name",S},{"lat",N},{"lon",N},{"alt",N},{"site_type",S}}));

    // ── Building / spatial ───────────────────────────────────────────
    wg.registerSchema(makeSchema("building", {{"name",S},{"lat",N},{"lon",N},{"alt",N},{"height",N},{"levels",N},{"osm_way_id",N},{"bim_source",S}}, {"spatial","stationary"}));
    wg.registerSchema(makeSchema("floor", {{"label",S},{"elevation",N},{"height",N}}));
    wg.registerSchema(makeSchema("zone", {{"label",S},{"zone_type",S},{"ceiling_height",N}}));

    // ── Infrastructure ───────────────────────────────────────────────
    wg.registerSchema(makeSchema("duct", {{"label",S},{"diameter",N},{"flow_dir",S}}));
    wg.registerSchema(makeSchema("elevator", {{"label",S},{"capacity_kg",N},{"current_floor",S},{"status",S}}));
    wg.registerSchema(makeSchema("stairwell", {{"label",S}}));

    // ── Sensors ──────────────────────────────────────────────────────
    wg.registerSchema(makeSchema("sensor", {{"sensor_type",S},{"view_degrees",N},{"view_range",N},{"reading",N},{"unit",S},{"ip",S},{"protocol",S},{"status",S}}, {"spatial"}));
    wg.registerSchema(makeSchema("wifi_network", {{"ssid",S},{"bssid",S},{"channel",N},{"rssi",N},{"encryption",S}}));

    // ── People ───────────────────────────────────────────────────────
    wg.registerSchema(makeSchema("person", {{"name",S},{"role",S},{"skill",S},{"status",S},{"lat",N},{"lon",N},{"floor_id",S},{"speed_mps",N}}, {"spatial","mobile"}));

    // ── Devices ──────────────────────────────────────────────────────
    wg.registerSchema(makeSchema("device", {{"name",S},{"device_type",S},{"brand",S},{"ip",S},{"status",S},{"power_watts",N}}));

    // ── Vehicles ─────────────────────────────────────────────────────
    wg.registerSchema(makeSchema("vehicle", {{"name",S},{"vehicle_type",S},{"lat",N},{"lon",N},{"heading",N},{"speed_mps",N},{"status",S},{"capacity_kg",N},{"current_load",N}}, {"spatial","mobile"}));

    // ── Content / Ads ────────────────────────────────────────────────
    wg.registerSchema(makeSchema("billboard", {{"label",S},{"content_url",S},{"content_type",S},{"target_tags",S}}));
    wg.registerSchema(makeSchema("content_push", {{"title",S},{"body",S},{"target_role",S},{"priority",N},{"status",S}}));

    // ── Mining / Industrial ──────────────────────────────────────────
    wg.registerSchema(makeSchema("seam", {{"mineral_type",S},{"total_tonnes",N},{"remaining_tonnes",N}}, {"spatial","stationary"}));
    wg.registerSchema(makeSchema("excavator", {{"extraction_rate_tph",N},{"status",S},{"current_load",N},{"capacity",N}}, {"spatial"}));
    wg.registerSchema(makeSchema("conveyor_belt", {{"speed_mps",N},{"length_m",N},{"capacity_tonnes",N},{"current_load",N},{"transit_progress",N}}, {"spatial"}));
    wg.registerSchema(makeSchema("crusher", {{"input_rate_tph",N},{"waste_ratio",N},{"status",S}}, {"spatial"}));
    wg.registerSchema(makeSchema("stockpile", {{"material_type",S},{"tonnes",N},{"max_tonnes",N}}, {"spatial","container"}));
    wg.registerSchema(makeSchema("factory", {{"process_type",S},{"input_rate_tph",N},{"output_rate_tph",N},{"status",S}}, {"spatial"}));

    // ── Task / Workflow primitives ───────────────────────────────────
    wg.registerSchema(makeSchema("task", {{"title",S},{"description",S},{"assigned_to",S},{"status",S},{"priority",N},{"due_time",N}}));
    wg.registerSchema(makeSchema("assembly_station", {{"label",S},{"station_type",S},{"status",S},{"throughput",N}}, {"spatial"}));

    // ── Road segment (for routing) ───────────────────────────────────
    wg.registerSchema(makeSchema("road_segment", {{"name",S},{"road_type",S},{"length_m",N},{"width_m",N},{"speed_limit",N}}, {"spatial"}));

}

void initSchemaVisuals() {
    schema_visuals["vehicle"]          = {"/assets/icons/truck.svg", ""};
    schema_visuals["person"]           = {"/assets/icons/person.svg", ""};
    schema_visuals["sensor"]           = {"/assets/icons/sensor.svg", ""};
    schema_visuals["site"]             = {"/assets/icons/site.svg", ""};
    schema_visuals["building"]         = {"/assets/icons/building.svg", ""};
    schema_visuals["assembly_station"] = {"/assets/icons/crusher.svg", ""};
    schema_visuals["stockpile"]        = {"/assets/icons/stockpile.svg", ""};
    schema_visuals["conveyor_belt"]    = {"/assets/icons/conveyor.svg", ""};
    schema_visuals["excavator"]        = {"/assets/icons/excavator.svg", ""};
    schema_visuals["crusher"]          = {"/assets/icons/crusher.svg", ""};
}

// ════════════════════════════════════════════════════════════════════════════════
// §P4  LLM WORKFLOW GENERATION — PROTOCOL & EXAMPLES
// ════════════════════════════════════════════════════════════════════════════════
//
// The platform exposes a JSON protocol that an LLM can produce.
// A user types a natural language prompt, the LLM generates an "operations"
// JSON array, and the platform executes it against the WorldGraph.
//
// Operation types:
//   create_entity:  { op: "create_entity", id, schema, properties, position }
//   set_property:   { op: "set_property", entity_id, key, value }
//   add_relation:   { op: "add_relation", source, target, type, properties }
//   remove_relation:{ op: "remove_relation", source, target, type }
//   create_intent:  { op: "create_intent", entity_id, direction, resource_type, provisions/requirements }
//   add_match_rule: { op: "add_match_rule", resource_type, conditions, auto_contract, auto_workflow }
//   add_workflow:   { op: "add_workflow", name, steps[], on_complete }
//   start_workflow: { op: "start_workflow", name, contract_id }
//   push_channel:   { op: "push_channel", entity_id, channel, data }
//   delete_entity:  { op: "delete_entity", entity_id }

// Helper: convert JSON value to world_model Value
Value jsonToValue(const json& v) {
    if (v.is_string())  return Value::string(v.get<std::string>());
    if (v.is_number())  return Value::number(v.get<double>());
    if (v.is_boolean()) return Value::boolean(v.get<bool>());
    return Value::jsonVal(v);
}

// Helper: set properties on an entity from a JSON object
void setEntityProps(WorldGraph& wg, const std::string& id, const json& props) {
    auto* e = wg.getEntity(id);
    if (!e) return;
    for (auto& [k, v] : props.items())
        e->setProperty(k, jsonToValue(v));
}

// Helper: add a relation via the Relation struct
void addRelation(WorldGraph& wg, const std::string& src, const std::string& tgt,
                 const std::string& type, const json& props = json::object()) {
    Relation r;
    r.type = type;
    r.source_id = src;
    r.target_id = tgt;
    if (props.is_object())
        for (auto& [k, v] : props.items())
            r.properties[k] = jsonToValue(v);
    wg.relations.add(std::move(r));
}

// Helper: build a WorkflowDef from JSON
// Supports both simple format (auto-wired sequential) and full format (explicit transitions)
WorkflowDef workflowDefFromJson(const json& op) {
    WorkflowDef def;
    def.id = op.value("name", op.value("id", "wf-" + std::to_string(rand())));
    def.label = def.id;
    auto& steps_j = op["steps"];
    for (size_t i = 0; i < steps_j.size(); ++i) {
        WorkflowStep step;
        step.id = steps_j[i].value("name", steps_j[i].value("id", "step-" + std::to_string(i)));
        step.label = steps_j[i].value("label", step.id);

        // Entry/exit scripts (accept both lua_action and entry_script)
        if (steps_j[i].contains("entry_script"))
            step.entry_script = steps_j[i]["entry_script"];
        else if (steps_j[i].contains("lua_action"))
            step.entry_script = steps_j[i]["lua_action"];
        if (steps_j[i].contains("exit_script"))
            step.exit_script = steps_j[i]["exit_script"];

        // Explicit transitions if provided, otherwise auto-wire to next step
        if (steps_j[i].contains("transitions")) {
            for (auto& tj : steps_j[i]["transitions"]) {
                WorkflowTransition wt;
                wt.target_step_id = tj.value("target_step_id", tj.value("target", ""));
                wt.event_name = tj.value("event_name", tj.value("event", ""));
                wt.condition = tj.value("condition", "");
                step.transitions.push_back(wt);
            }
        } else if (i + 1 < steps_j.size()) {
            WorkflowTransition wt;
            std::string next_id = steps_j[i+1].value("name", steps_j[i+1].value("id", "step-" + std::to_string(i+1)));
            wt.target_step_id = next_id;
            step.transitions.push_back(wt);
        }
        def.steps.push_back(std::move(step));
    }
    if (!def.steps.empty()) {
        def.initial_step_id = op.value("initial_step_id", def.steps.front().id);
        def.terminal_step_id = op.value("terminal_step_id", def.steps.back().id);
    }
    return def;
}

// Execute a batch of operations from LLM output
json executeLLMOperations(WorldGraph& wg, const json& operations) {
    PROFILE_SCOPE("llm:execute_batch");
    json results = json::array();

    for (auto& op : operations) {
        std::string type = op["op"];
        json result = {{"op", type}};
        auto op_start = Profiler::begin();

        try {
            if (type == "create_entity") {
                std::string id = op["id"];
                std::string schema = op["schema"];
                wg.createEntity(id, schema);

                if (op.contains("properties"))
                    setEntityProps(wg, id, op["properties"]);

                if (op.contains("position")) {
                    auto& pos = op["position"];
                    auto* e = wg.getEntity(id);
                    if (e) e->position = Vec3f{pos[0].get<float>(), pos[1].get<float>(), pos[2].get<float>()};
                }

                if (op.contains("bounds")) {
                    auto* e = wg.getEntity(id);
                    if (e) {
                        auto& b = op["bounds"];
                        AABB3f box;
                        box.min = {b["min"][0].get<float>(), b["min"][1].get<float>(), b["min"][2].get<float>()};
                        box.max = {b["max"][0].get<float>(), b["max"][1].get<float>(), b["max"][2].get<float>()};
                        e->bounds = box;
                    }
                }

                result["status"] = "ok";
                result["id"] = id;
            }
            else if (type == "set_property") {
                std::string eid = op["entity_id"];
                auto* e = wg.getEntity(eid);
                if (e) e->setProperty(op["key"], jsonToValue(op["value"]));
                result["status"] = "ok";
            }
            else if (type == "add_relation") {
                addRelation(wg, op["source"], op["target"], op["type"],
                           op.value("properties", json::object()));
                result["status"] = "ok";
            }
            else if (type == "remove_relation") {
                wg.relations.remove(op["source"], op["target"], op["type"]);
                result["status"] = "ok";
            }
            else if (type == "create_intent") {
                std::string eid = op["entity_id"];
                Intent::Direction dir = (op["direction"] == "OFFER") ?
                    Intent::OFFER : Intent::NEED;
                std::string res_type = op["resource_type"];
                json prov = op.value("provisions", json::object());
                json req = op.value("requirements", json::object());
                wg.createIntent(eid, res_type, dir, prov, req);
                result["status"] = "ok";
            }
            else if (type == "add_match_rule") {
                MatchRule rule;
                rule.resource_type = op["resource_type"];
                if (op.contains("lua_scorer"))
                    rule.lua_scorer = op["lua_scorer"];
                rule.auto_contract = op.value("auto_contract", false);
                if (op.contains("auto_workflow"))
                    rule.workflow_def_id = op["auto_workflow"];
                wg.addMatchRule(rule);
                result["status"] = "ok";
            }
            else if (type == "add_workflow") {
                WorkflowDef def = workflowDefFromJson(op);
                wg.addWorkflowDef(def);
                result["status"] = "ok";
                result["id"] = def.id;
            }
            else if (type == "start_workflow") {
                std::string def_id = op.value("name", op.value("id", ""));
                std::string contract_id = op.value("contract_id", "");
                wg.startWorkflow(def_id, contract_id);
                result["status"] = "ok";
            }
            else if (type == "push_channel") {
                std::string eid = op["entity_id"];
                std::string channel = op["channel"];
                wg.pushChannelData(eid, channel, jsonToValue(op["data"]));
                result["status"] = "ok";
            }
            else if (type == "delete_entity") {
                wg.removeEntity(op["entity_id"]);
                result["status"] = "ok";
            }
            // ── A10: Extended LLM operations ─────────────────────
            else if (type == "register_event_def") {
                EventDef def;
                def.name = op["name"];
                def.schema_id = op.value("schema_id", "");
                def.severity = op.value("severity", "info");
                def.payload_schema = op.value("payload_schema", json::object());
                wg.events.registerDef(std::move(def));
                result["status"] = "ok";
            }
            else if (type == "emit_event") {
                wg.events.emit(op["event_name"], op["entity_id"],
                    jsonToValue(op.value("payload", json())));
                result["status"] = "ok";
            }
            else if (type == "add_spatial_trigger") {
                auto st = SpatialTrigger::fromJson(op);
                wg.spatial_triggers.push_back(std::move(st));
                result["status"] = "ok";
            }
            else if (type == "add_dataflow_node") {
                auto node = DataflowNode::fromJson(op);
                wg.dataflow.addNode(std::move(node));
                result["status"] = "ok";
            }
            else if (type == "add_dataflow_edge") {
                auto edge = DataflowEdge::fromJson(op);
                wg.dataflow.addEdge(std::move(edge));
                result["status"] = "ok";
            }
            else if (type == "set_ephemeral") {
                std::string eid = op["entity_id"];
                std::string key = op["key"];
                Value val = jsonToValue(op["value"]);
                uint64_t ttl_ms = op.value("ttl_ms", (uint64_t)30000);
                wg.setPropertyEphemeral("", eid, key, val, ttl_ms);
                result["status"] = "ok";
            }
            else if (type == "add_principal") {
                Principal p;
                p.id = op["id"];
                p.label = op.value("label", p.id);
                if (op.contains("grants"))
                    for (auto& gj : op["grants"])
                        p.grants.push_back(Principal::Grant::fromJson(gj));
                wg.addPrincipal(p);
                result["status"] = "ok";
            }
            else {
                result["status"] = "error";
                result["message"] = "unknown operation: " + type;
            }
        } catch (const std::exception& ex) {
            result["status"] = "error";
            result["message"] = ex.what();
        }

        Profiler::end("llm:op:" + type, op_start);
        results.push_back(result);
    }

    return results;
}

// Example prompts — ALL entities have lat/lon so they show on the map
json getExamplePrompts() {
    return json::array({
        // ── 1. Coal mine near Newcastle, Australia ───────────────────
        {
            {"prompt", "Set up a coal mine with excavator, conveyor, and crusher near Newcastle, Australia."},
            {"category", "mining"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "seam-coal"}, {"schema", "site"},
                 {"properties", {{"name", "Coal Seam Alpha"}, {"lat", -32.928}, {"lon", 151.68}, {"site_type", "ore_body"},
                  {"mineral_type", "coal"}, {"total_tonnes", 50000}, {"remaining_tonnes", 50000}}}},
                {{"op", "create_entity"}, {"id", "exc-coal-01"}, {"schema", "vehicle"},
                 {"properties", {{"name", "Excavator K-01"}, {"lat", -32.9275}, {"lon", 151.6805},
                  {"vehicle_type", "excavator"}, {"status", "extracting"}, {"extraction_rate_tph", 200}, {"current_load", 0}, {"capacity_kg", 80000}}}},
                {{"op", "create_entity"}, {"id", "conv-coal-01"}, {"schema", "assembly_station"},
                 {"properties", {{"name", "Conveyor Belt 1"}, {"lat", -32.926}, {"lon", 151.681},
                  {"station_type", "conveyor"}, {"status", "active"}, {"throughput", 300}}}},
                {{"op", "create_entity"}, {"id", "crush-coal-01"}, {"schema", "assembly_station"},
                 {"properties", {{"name", "Primary Crusher"}, {"lat", -32.924}, {"lon", 151.682},
                  {"station_type", "crusher"}, {"status", "active"}, {"throughput", 500}, {"waste_ratio", 0.3}}}},
                {{"op", "create_entity"}, {"id", "stockpile-coal"}, {"schema", "site"},
                 {"properties", {{"name", "Coal Stockpile"}, {"lat", -32.922}, {"lon", 151.683},
                  {"site_type", "stockpile"}, {"material_type", "coal"}, {"tonnes", 0}, {"max_tonnes", 20000}}}},
                {{"op", "add_relation"}, {"source", "seam-coal"}, {"target", "exc-coal-01"}, {"type", "feeds_into"}},
                {{"op", "add_relation"}, {"source", "exc-coal-01"}, {"target", "conv-coal-01"}, {"type", "feeds_into"}},
                {{"op", "add_relation"}, {"source", "conv-coal-01"}, {"target", "crush-coal-01"}, {"type", "feeds_into"}},
                {{"op", "add_relation"}, {"source", "crush-coal-01"}, {"target", "stockpile-coal"}, {"type", "feeds_into"}},
                {{"op", "create_intent"}, {"entity_id", "exc-coal-01"}, {"direction", "OFFER"},
                 {"resource_type", "raw_coal"}, {"provisions", {{"type", "coal"}, {"rate_tph", 200}}}},
                {{"op", "create_intent"}, {"entity_id", "crush-coal-01"}, {"direction", "NEED"},
                 {"resource_type", "raw_coal"}, {"requirements", {{"type", "coal"}}}},
                {{"op", "add_match_rule"}, {"resource_type", "raw_coal"}, {"auto_contract", true}},
            })}
        },

        // ── 2. Building with sensors — San Francisco ────────────────
        {
            {"prompt", "Create a 3-floor office building in San Francisco with temperature and occupancy sensors."},
            {"category", "building"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "bld-sf-hq"}, {"schema", "building"},
                 {"properties", {{"name", "SF Headquarters"}, {"lat", 37.7749}, {"lon", -122.4194}, {"height", 12}, {"levels", 3}}}},
                {{"op", "create_entity"}, {"id", "temp-g"}, {"schema", "sensor"},
                 {"properties", {{"name", "Temp Sensor Ground"}, {"lat", 37.77485}, {"lon", -122.41935},
                  {"sensor_type", "temperature"}, {"unit", "C"}, {"reading", 22.5}, {"status", "active"}}}},
                {{"op", "create_entity"}, {"id", "occ-g"}, {"schema", "sensor"},
                 {"properties", {{"name", "Occupancy Ground"}, {"lat", 37.77495}, {"lon", -122.41945},
                  {"sensor_type", "occupancy"}, {"reading", 42}, {"status", "active"}}}},
                {{"op", "create_entity"}, {"id", "temp-1"}, {"schema", "sensor"},
                 {"properties", {{"name", "Temp Sensor L1"}, {"lat", 37.77488}, {"lon", -122.41930},
                  {"sensor_type", "temperature"}, {"unit", "C"}, {"reading", 21.0}, {"status", "active"}}}},
                {{"op", "create_entity"}, {"id", "occ-1"}, {"schema", "sensor"},
                 {"properties", {{"name", "Occupancy L1"}, {"lat", 37.77498}, {"lon", -122.41950},
                  {"sensor_type", "occupancy"}, {"reading", 28}, {"status", "active"}}}},
                {{"op", "add_relation"}, {"source", "bld-sf-hq"}, {"target", "temp-g"}, {"type", "has_sensor"}},
                {{"op", "add_relation"}, {"source", "bld-sf-hq"}, {"target", "occ-g"}, {"type", "has_sensor"}},
                {{"op", "add_relation"}, {"source", "bld-sf-hq"}, {"target", "temp-1"}, {"type", "has_sensor"}},
                {{"op", "add_relation"}, {"source", "bld-sf-hq"}, {"target", "occ-1"}, {"type", "has_sensor"}},
            })}
        },

        // ── 3. Assembly line — Detroit ───────────────────────────────
        {
            {"prompt", "Create an assembly line with welding, painting, and QC stations in Detroit."},
            {"category", "manufacturing"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "station-weld"}, {"schema", "assembly_station"},
                 {"properties", {{"name", "Welding Bay"}, {"lat", 42.3314}, {"lon", -83.0458},
                  {"station_type", "welding"}, {"status", "active"}, {"throughput", 10}}}},
                {{"op", "create_entity"}, {"id", "station-paint"}, {"schema", "assembly_station"},
                 {"properties", {{"name", "Paint Booth"}, {"lat", 42.3318}, {"lon", -83.0452},
                  {"station_type", "painting"}, {"status", "active"}, {"throughput", 8}}}},
                {{"op", "create_entity"}, {"id", "station-qc"}, {"schema", "assembly_station"},
                 {"properties", {{"name", "QC Inspection"}, {"lat", 42.3322}, {"lon", -83.0446},
                  {"station_type", "qc"}, {"status", "active"}, {"throughput", 15}}}},
                {{"op", "create_entity"}, {"id", "wkr-alice"}, {"schema", "person"},
                 {"properties", {{"name", "Alice"}, {"lat", 42.3315}, {"lon", -83.0457},
                  {"role", "worker"}, {"skill", "welding"}, {"status", "active"}}}},
                {{"op", "create_entity"}, {"id", "wkr-bob"}, {"schema", "person"},
                 {"properties", {{"name", "Bob"}, {"lat", 42.3319}, {"lon", -83.0451},
                  {"role", "worker"}, {"skill", "painting"}, {"status", "active"}}}},
                {{"op", "add_relation"}, {"source", "station-weld"}, {"target", "station-paint"}, {"type", "feeds_into"}},
                {{"op", "add_relation"}, {"source", "station-paint"}, {"target", "station-qc"}, {"type", "feeds_into"}},
                {{"op", "add_relation"}, {"source", "wkr-alice"}, {"target", "station-weld"}, {"type", "assigned_to"}},
                {{"op", "add_relation"}, {"source", "wkr-bob"}, {"target", "station-paint"}, {"type", "assigned_to"}},
                {{"op", "create_intent"}, {"entity_id", "station-weld"}, {"direction", "OFFER"},
                 {"resource_type", "welded_part"}, {"provisions", {{"quality", "standard"}}}},
                {{"op", "create_intent"}, {"entity_id", "station-paint"}, {"direction", "NEED"},
                 {"resource_type", "welded_part"}, {"requirements", {{"quality", "standard"}}}},
                {{"op", "add_match_rule"}, {"resource_type", "welded_part"}, {"auto_contract", true}},
            })}
        },

        // ── 4. Fleet tracking — San Francisco ───────────────────────
        {
            {"prompt", "Track a fleet of 3 delivery trucks around San Francisco with a central depot."},
            {"category", "logistics"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "depot-sf"}, {"schema", "site"},
                 {"properties", {{"name", "SF Depot"}, {"lat", 37.7695}, {"lon", -122.4290},
                  {"site_type", "depot"}}}},
                {{"op", "create_entity"}, {"id", "truck-a"}, {"schema", "vehicle"},
                 {"properties", {{"name", "Truck Alpha"}, {"lat", 37.78}, {"lon", -122.41},
                  {"vehicle_type", "truck"}, {"speed_mps", 15}, {"status", "in_transit"}, {"capacity_kg", 5000}, {"current_load", 3200}}}},
                {{"op", "create_entity"}, {"id", "truck-b"}, {"schema", "vehicle"},
                 {"properties", {{"name", "Truck Bravo"}, {"lat", 37.77}, {"lon", -122.42},
                  {"vehicle_type", "truck"}, {"speed_mps", 0}, {"status", "loading"}, {"capacity_kg", 5000}, {"current_load", 0}}}},
                {{"op", "create_entity"}, {"id", "truck-c"}, {"schema", "vehicle"},
                 {"properties", {{"name", "Truck Charlie"}, {"lat", 37.76}, {"lon", -122.40},
                  {"vehicle_type", "truck"}, {"speed_mps", 12}, {"status", "returning"}, {"capacity_kg", 5000}, {"current_load", 0}}}},
                {{"op", "add_relation"}, {"source", "truck-a"}, {"target", "depot-sf"}, {"type", "assigned_to"}},
                {{"op", "add_relation"}, {"source", "truck-b"}, {"target", "depot-sf"}, {"type", "assigned_to"}},
                {{"op", "add_relation"}, {"source", "truck-c"}, {"target", "depot-sf"}, {"type", "assigned_to"}},
            })}
        },

        // ── 5. Smart building — New York ────────────────────────────
        {
            {"prompt", "Set up a smart office in Manhattan with workers, billboards, and task assignment."},
            {"category", "smart_building"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "bld-smart"}, {"schema", "building"},
                 {"properties", {{"name", "Smart Office NYC"}, {"lat", 40.7128}, {"lon", -74.006}, {"height", 15}, {"levels", 4}}}},
                {{"op", "create_entity"}, {"id", "lobby-screen"}, {"schema", "billboard"},
                 {"properties", {{"name", "Lobby Display"}, {"lat", 40.7127}, {"lon", -74.0059},
                  {"content_type", "video"}, {"target_tags", "welcome,safety"}}}},
                {{"op", "create_entity"}, {"id", "cafe-screen"}, {"schema", "billboard"},
                 {"properties", {{"name", "Cafe Display"}, {"lat", 40.7129}, {"lon", -74.0061},
                  {"content_type", "video"}, {"target_tags", "food,social"}}}},
                {{"op", "create_entity"}, {"id", "wkr-alice"}, {"schema", "person"},
                 {"properties", {{"name", "Alice"}, {"lat", 40.7128}, {"lon", -74.0058},
                  {"role", "engineer"}, {"skill", "electrical"}, {"status", "active"}}}},
                {{"op", "create_entity"}, {"id", "task-repair"}, {"schema", "task"},
                 {"properties", {{"name", "Fix HVAC Unit 3"}, {"lat", 40.71285}, {"lon", -74.00595},
                  {"status", "pending"}, {"priority", 2}}}},
                {{"op", "add_relation"}, {"source", "bld-smart"}, {"target", "lobby-screen"}, {"type", "contains"}},
                {{"op", "add_relation"}, {"source", "bld-smart"}, {"target", "cafe-screen"}, {"type", "contains"}},
                {{"op", "create_intent"}, {"entity_id", "task-repair"}, {"direction", "NEED"},
                 {"resource_type", "worker_nyc"}, {"requirements", {{"skill", "electrical"}}}},
                {{"op", "create_intent"}, {"entity_id", "wkr-alice"}, {"direction", "OFFER"},
                 {"resource_type", "worker_nyc"}, {"provisions", {{"skill", "electrical"}, {"available", true}}}},
                {{"op", "add_match_rule"}, {"resource_type", "worker_nyc"}, {"auto_contract", true}},
            })}
        },

        // ── 6. Ship tracking — Pacific route ────────────────────────
        {
            {"prompt", "Track a cargo ship from Shanghai to Los Angeles with port entities."},
            {"category", "maritime"},
            {"operations", json::array({
                {{"op", "create_entity"}, {"id", "port-shanghai"}, {"schema", "site"},
                 {"properties", {{"name", "Port Shanghai"}, {"lat", 31.23}, {"lon", 121.47}, {"site_type", "port"}}}},
                {{"op", "create_entity"}, {"id", "port-la"}, {"schema", "site"},
                 {"properties", {{"name", "Port Los Angeles"}, {"lat", 33.74}, {"lon", -118.27}, {"site_type", "port"}}}},
                {{"op", "create_entity"}, {"id", "ship-pacific"}, {"schema", "vehicle"},
                 {"properties", {{"name", "MV Pacific Star"}, {"lat", 35.0}, {"lon", -160.0},
                  {"vehicle_type", "ship"}, {"speed_mps", 10}, {"status", "in_transit"}, {"capacity_kg", 50000000}, {"current_load", 42000000}}}},
                {{"op", "add_relation"}, {"source", "ship-pacific"}, {"target", "port-shanghai"}, {"type", "departed_from"}},
                {{"op", "add_relation"}, {"source", "ship-pacific"}, {"target", "port-la"}, {"type", "heading_to"}},
            })}
        },
    });
}

// Generate the LLM system prompt that teaches the model how to produce operations
std::string getLLMSystemPrompt(WorldGraph& wg) {
    std::ostringstream ss;
    ss << "You are a WorldGraph workflow generator for the Surds digital twin platform.\n\n"
       << "Available schemas:\n";

    // List all registered schemas with their properties
    auto state = wg.toJson();
    if (state.contains("schemas")) {
        for (auto& [name, schema] : state["schemas"].items()) {
            ss << "  - " << name << ": ";
            if (schema.contains("properties")) {
                bool first = true;
                for (auto& [pname, pdef] : schema["properties"].items()) {
                    if (!first) ss << ", ";
                    ss << pname << "(" << pdef.value("type", "STRING") << ")";
                    first = false;
                }
            }
            ss << "\n";
        }
    }

    ss << "\nRelation types: contains, feeds_into, assigned_to, monitors, has_sensor, "
       << "departed_from, heading_to, connected_to, owns, manages, supplies, receives\n\n"
       << "Output a JSON array of operations. Each operation is one of:\n"
       << "  {\"op\":\"create_entity\", \"id\":\"...\", \"schema\":\"...\", \"properties\":{...}, \"position\":[x,y,z]}\n"
       << "  {\"op\":\"set_property\", \"entity_id\":\"...\", \"key\":\"...\", \"value\":...}\n"
       << "  {\"op\":\"add_relation\", \"source\":\"...\", \"target\":\"...\", \"type\":\"...\", \"properties\":{...}}\n"
       << "  {\"op\":\"create_intent\", \"entity_id\":\"...\", \"direction\":\"OFFER|NEED\", \"resource_type\":\"...\", \"provisions|requirements\":{...}}\n"
       << "  {\"op\":\"add_match_rule\", \"resource_type\":\"...\", \"auto_contract\":true, \"auto_workflow\":\"...\"}\n"
       << "  {\"op\":\"add_workflow\", \"name\":\"...\", \"steps\":[{\"name\":\"...\", \"duration_s\":N}, ...]}\n"
       << "  {\"op\":\"start_workflow\", \"name\":\"...\", \"contract_id\":\"...\"}\n"
       << "  {\"op\":\"delete_entity\", \"entity_id\":\"...\"}\n\n"
       << "Rules:\n"
       << "- Entity IDs should be kebab-case (e.g., truck-01, sensor-temp-lobby)\n"
       << "- Use appropriate schemas for entity types\n"
       << "- Add relations to show spatial containment (contains) and material/data flow (feeds_into)\n"
       << "- Use intents + match rules for automatic contract formation\n"
       << "- Use workflows to define multi-step processes\n"
       << "- For geo-positioned entities, set lat/lon properties\n"
       << "- For local-positioned entities, use the position array [x, y, z] in meters\n\n"
       << "Output ONLY the JSON array, no explanation.\n";

    return ss.str();
}

// ════════════════════════════════════════════════════════════════════════════════
// §P5  GLOBAL STATE
// ════════════════════════════════════════════════════════════════════════════════

WorldGraph wg;
std::mutex wg_mtx;
std::unordered_map<std::string, OSMTile> osm_tiles;
std::mutex osm_mtx;
std::atomic<bool> running{true};
std::atomic<uint64_t> tick_count{0};

// ════════════════════════════════════════════════════════════════════════════════
// §P6  SIMULATION TICK
// ════════════════════════════════════════════════════════════════════════════════

// Time scale: each 0.5s real tick = 60 simulated seconds (2 min/s)
static constexpr double SIM_TIME_SCALE = 120.0;

// Helper: get double property or 0
static double prop(Entity* e, const char* key) {
    return e->getProperty(key).num_val;
}
static std::string sprop(Entity* e, const char* key) {
    return e->getProperty(key).str_val;
}
static void setP(Entity* e, const char* key, double v) {
    e->setProperty(key, Value::number(v));
}
static void setS(Entity* e, const char* key, const std::string& v) {
    e->setProperty(key, Value::string(v));
}

// Find first entity connected by relation type
static Entity* findTarget(WorldGraph& wg, const std::string& src, const std::string& relType,
                           const std::string& schema_filter = "") {
    auto rels = wg.relations.getRelations(src, relType);
    for (auto* r : rels) {
        auto* e = wg.getEntity(r->target_id);
        if (e && (schema_filter.empty() || e->schema_id == schema_filter))
            return e;
    }
    return nullptr;
}

// Find all target entities connected by relation type
static std::vector<Entity*> findTargets(WorldGraph& wg, const std::string& src,
                                         const std::string& relType) {
    std::vector<Entity*> result;
    auto rels = wg.relations.getRelations(src, relType);
    for (auto* r : rels) {
        auto* e = wg.getEntity(r->target_id);
        if (e) result.push_back(e);
    }
    return result;
}

void simulationTick(float dt) {
    PROFILE_SCOPE("sim:tick");
    auto lock_start = Profiler::begin();
    std::lock_guard<std::mutex> lock(wg_mtx);
    Profiler::end("sim:tick:lock_wait", lock_start);

    double sim_dt = dt * SIM_TIME_SCALE;
    auto tick_start = Profiler::begin();

    // Collect all entities by schema for generic simulation
    auto state = wg.toJson();
    std::vector<std::string> all_ids;
    if (state.contains("entities"))
        for (auto& [id, _] : state["entities"].items())
            all_ids.push_back(id);

    // ── 1. Extractors: vehicles with extraction_rate_tph and status=extracting
    //       Pull material from seam/site connected via feeds_into (reverse: seam feeds_into excavator)
    for (auto& eid : all_ids) {
        auto* e = wg.getEntity(eid);
        if (!e) continue;
        if (e->schema_id != "vehicle") continue;
        double rate = prop(e, "extraction_rate_tph");
        if (rate <= 0) continue;  // not an excavator
        std::string status = sprop(e, "status");
        if (status != "extracting" && status != "dumping") continue;

        double load = prop(e, "current_load");
        double capacity = prop(e, "capacity_kg");
        if (capacity <= 0) capacity = prop(e, "capacity");
        if (capacity <= 0) capacity = 80000;

        // Find source seam: entities that have a feeds_into relation TO this vehicle
        // Search relations where target=eid
        Entity* seam = nullptr;
        for (auto& sid : all_ids) {
            auto rels = wg.relations.getRelations(sid, "feeds_into");
            for (auto* r : rels) {
                if (r->target_id == eid) {
                    auto* s = wg.getEntity(sid);
                    if (s && s->schema_id == "site" && prop(s, "remaining_tonnes") > 0)
                        seam = s;
                }
            }
            if (seam) break;
        }

        if (!seam) { setS(e, "status", "idle"); continue; }

        double remaining = prop(seam, "remaining_tonnes");
        double extracted = std::min(rate * sim_dt / 3600.0, remaining);
        // Convert TPH to kg: rate is in tonnes/hour, load is in kg
        double extracted_kg = extracted * 1000.0;
        double new_load = load + extracted_kg;

        seam->setProperty("remaining_tonnes", Value::number(remaining - extracted));
        setP(e, "current_load", new_load);

        if (new_load >= capacity) {
            setP(e, "current_load", 0);
            setS(e, "status", "dumping");

            // Dump to connected downstream entities (conveyor, crusher, stockpile)
            auto targets = findTargets(wg, eid, "feeds_into");
            for (auto* tgt : targets) {
                if (tgt->schema_id == "assembly_station" || tgt->schema_id == "conveyor_belt") {
                    double tgt_load = prop(tgt, "current_load");
                    setP(tgt, "current_load", tgt_load + new_load);
                } else if (tgt->schema_id == "site") {
                    double tonnes = prop(tgt, "tonnes");
                    setP(tgt, "tonnes", tonnes + new_load / 1000.0);
                }
            }
        } else {
            setS(e, "status", "extracting");
        }
    }

    // ── 2. Assembly stations: process material and pass downstream
    //       Stations with throughput: consume current_load or input, produce output
    for (auto& eid : all_ids) {
        auto* e = wg.getEntity(eid);
        if (!e || e->schema_id != "assembly_station") continue;

        double throughput = prop(e, "throughput");
        if (throughput <= 0) continue;
        std::string status = sprop(e, "status");
        if (status != "active") continue;

        std::string stype = sprop(e, "station_type");
        double waste_ratio = prop(e, "waste_ratio");

        // How much can we process this tick?
        double process_rate = throughput * sim_dt / 3600.0;  // tonnes this tick

        // Check for input: current_load (from upstream dump) or input_buffer
        double input = prop(e, "current_load");
        if (input <= 0) input = prop(e, "input_buffer");

        double processed = std::min(input, process_rate);
        if (processed <= 0) continue;

        // Consume input
        if (prop(e, "current_load") > 0)
            setP(e, "current_load", prop(e, "current_load") - processed);
        else
            setP(e, "input_buffer", prop(e, "input_buffer") - processed);

        // Track total processed
        double pt = prop(e, "processed_total");
        setP(e, "processed_total", pt + processed);

        // Output: subtract waste, push downstream
        double ore_out = processed * (1.0 - waste_ratio);
        double waste_out = processed * waste_ratio;

        auto targets = findTargets(wg, eid, "feeds_into");
        for (auto* tgt : targets) {
            if (tgt->schema_id == "site") {
                double cur = prop(tgt, "tonnes");
                double mx = prop(tgt, "max_tonnes");
                double add = ore_out;
                if (mx > 0) add = std::min(add, mx - cur);
                setP(tgt, "tonnes", cur + add);
            } else if (tgt->schema_id == "assembly_station") {
                double buf = prop(tgt, "input_buffer");
                setP(tgt, "input_buffer", buf + ore_out);
            }
        }

        // Output buffer for factories
        double ob = prop(e, "output_buffer");
        if (ob >= 0 && ore_out > 0 && targets.empty()) {
            setP(e, "output_buffer", ob + ore_out);
        }
    }

    // ── 3. Trucks: loading → in_transit → unloading → returning cycle
    for (auto& eid : all_ids) {
        auto* e = wg.getEntity(eid);
        if (!e || e->schema_id != "vehicle") continue;
        std::string vtype = sprop(e, "vehicle_type");
        if (vtype != "haul_truck") continue;

        std::string status = sprop(e, "status");
        double load = prop(e, "current_load");
        double capacity = prop(e, "capacity_kg");
        if (capacity <= 0) continue;

        // Find source (stockpile that feeds_into this truck) and destination
        Entity* source = nullptr;
        for (auto& sid : all_ids) {
            auto rels = wg.relations.getRelations(sid, "feeds_into");
            for (auto* r : rels) {
                if (r->target_id == eid) {
                    auto* s = wg.getEntity(sid);
                    if (s && s->schema_id == "site") source = s;
                }
            }
            if (source) break;
        }

        Entity* dest = nullptr;
        auto truck_targets = findTargets(wg, eid, "feeds_into");
        for (auto* t : truck_targets) {
            if (t->schema_id == "assembly_station" || t->schema_id == "site") {
                dest = t;
                break;
            }
        }

        if (status == "loading") {
            if (!source) continue;
            double available = prop(source, "tonnes") * 1000.0;  // to kg
            double to_load = std::min(capacity - load, std::min(available, 5000.0 * sim_dt));
            if (to_load > 0) {
                setP(source, "tonnes", prop(source, "tonnes") - to_load / 1000.0);
                setP(e, "current_load", load + to_load);
            }
            if (load + to_load >= capacity || (available <= to_load && load + to_load > 0)) {
                setS(e, "status", "in_transit");
                setP(e, "speed_mps", 8.0);
            }
        }
        else if (status == "in_transit") {
            // Move towards destination (interpolate lat/lon)
            if (source && source->position && dest && dest->position) {
                double total_dist = std::sqrt(
                    std::pow(dest->position->x - source->position->x, 2) +
                    std::pow(dest->position->y - source->position->y, 2));
                if (total_dist > 0) {
                    double speed = prop(e, "speed_mps");
                    if (speed <= 0) speed = 8.0;
                    // Progress: use a simple counter via the entity's distance to destination
                    double progress = 0;
                    if (e->position) {
                        double dx = dest->position->x - e->position->x;
                        double dy = dest->position->y - e->position->y;
                        double remaining_dist = std::sqrt(dx*dx + dy*dy);
                        progress = 1.0 - (remaining_dist / total_dist);
                    }
                    double new_progress = progress + speed * sim_dt / total_dist;
                    new_progress = std::min(new_progress, 1.0);

                    // Interpolate position
                    float t = (float)new_progress;
                    e->position = Vec3f{
                        source->position->x + (dest->position->x - source->position->x) * t,
                        source->position->y + (dest->position->y - source->position->y) * t,
                        source->position->z + (dest->position->z - source->position->z) * t
                    };

                    // Also interpolate lat/lon for map display
                    double src_lat = prop(source, "lat");
                    double src_lon = prop(source, "lon");
                    double dst_lat = prop(dest, "lat");
                    double dst_lon = prop(dest, "lon");
                    if (src_lat != 0 && dst_lat != 0) {
                        setP(e, "lat", src_lat + (dst_lat - src_lat) * t);
                        setP(e, "lon", src_lon + (dst_lon - src_lon) * t);
                    }

                    if (new_progress >= 1.0) {
                        setS(e, "status", "unloading");
                        setP(e, "speed_mps", 0);
                    }
                }
            } else {
                // No positions: just transition after some ticks
                setS(e, "status", "unloading");
            }
        }
        else if (status == "unloading") {
            // Dump load to destination
            if (dest) {
                if (dest->schema_id == "assembly_station") {
                    double buf = prop(dest, "input_buffer");
                    setP(dest, "input_buffer", buf + load / 1000.0);
                } else if (dest->schema_id == "site") {
                    double tonnes = prop(dest, "tonnes");
                    setP(dest, "tonnes", tonnes + load / 1000.0);
                }
            }
            setP(e, "current_load", 0);
            setS(e, "status", "returning");
            setP(e, "speed_mps", 12.0);
        }
        else if (status == "returning") {
            // Move back towards source
            if (source && source->position && dest && dest->position) {
                double total_dist = std::sqrt(
                    std::pow(dest->position->x - source->position->x, 2) +
                    std::pow(dest->position->y - source->position->y, 2));
                if (total_dist > 0) {
                    double speed = prop(e, "speed_mps");
                    if (speed <= 0) speed = 12.0;
                    double progress = 0;
                    if (e->position) {
                        double dx = source->position->x - e->position->x;
                        double dy = source->position->y - e->position->y;
                        double remaining_dist = std::sqrt(dx*dx + dy*dy);
                        progress = 1.0 - (remaining_dist / total_dist);
                    }
                    double new_progress = progress + speed * sim_dt / total_dist;
                    new_progress = std::min(new_progress, 1.0);

                    float t = (float)new_progress;
                    e->position = Vec3f{
                        dest->position->x + (source->position->x - dest->position->x) * t,
                        dest->position->y + (source->position->y - dest->position->y) * t,
                        dest->position->z + (source->position->z - dest->position->z) * t
                    };

                    double src_lat = prop(source, "lat");
                    double src_lon = prop(source, "lon");
                    double dst_lat = prop(dest, "lat");
                    double dst_lon = prop(dest, "lon");
                    if (src_lat != 0 && dst_lat != 0) {
                        setP(e, "lat", dst_lat + (src_lat - dst_lat) * t);
                        setP(e, "lon", dst_lon + (src_lon - dst_lon) * t);
                    }

                    if (new_progress >= 1.0) {
                        setS(e, "status", "loading");
                        setP(e, "speed_mps", 0);
                    }
                }
            } else {
                setS(e, "status", "loading");
            }
        }
    }

    // ── 4. Stockpile capacity clamping
    for (auto& eid : all_ids) {
        auto* e = wg.getEntity(eid);
        if (!e || e->schema_id != "site") continue;
        double tonnes = prop(e, "tonnes");
        double max_tonnes = prop(e, "max_tonnes");
        if (max_tonnes > 0 && tonnes > max_tonnes)
            setP(e, "tonnes", max_tonnes);
    }

    // ── 5. Sensor simulation: update readings with small random drift
    for (auto& eid : all_ids) {
        auto* e = wg.getEntity(eid);
        if (!e || e->schema_id != "sensor") continue;
        std::string status = sprop(e, "status");
        if (status != "active") continue;
        double reading = prop(e, "reading");
        // Small random fluctuation: ±2%
        double drift = reading * ((rand() % 100 - 50) / 2500.0);
        setP(e, "reading", std::max(0.0, reading + drift));
    }

    // ── 6. WorldGraph housekeeping (reactive rules, dataflow, spatial triggers)
    wg.tickAll();
    Profiler::end("sim:tick:simulation", tick_start);
    tick_count++;
}

// ════════════════════════════════════════════════════════════════════════════════
// §P6b DEFAULT MINING SCENE
// ════════════════════════════════════════════════════════════════════════════════
// Creates a realistic open-pit mine with geo-coordinates near Pilbara, WA
// (one of the world's largest iron ore mining regions).

void setupDefaultScene(WorldGraph& wg) {
    PROFILE_SCOPE("init:default_scene");

    // ── Mine site anchor: Pilbara, Western Australia ─────────────────
    // Real coords near Tom Price iron ore mine
    double base_lat = -22.6937, base_lon = 117.7931;

    // Helper: offset in meters → approx lat/lon
    auto offset = [&](double dy_m, double dx_m) -> std::pair<double,double> {
        double dlat = dy_m / 111320.0;
        double dlon = dx_m / (111320.0 * std::cos(base_lat * M_PI / 180.0));
        return { base_lat + dlat, base_lon + dlon };
    };

    auto mkEntity = [&](const std::string& id, const std::string& schema,
                        double lat, double lon,
                        std::initializer_list<std::pair<std::string, json>> props_list) {
        wg.createEntity(id, schema);
        auto* e = wg.getEntity(id);
        if (!e) return;
        e->setProperty("lat", Value::number(lat));
        e->setProperty("lon", Value::number(lon));
        for (auto& [k, v] : props_list) {
            if (v.is_string())       e->setProperty(k, Value::string(v.get<std::string>()));
            else if (v.is_number())  e->setProperty(k, Value::number(v.get<double>()));
            else if (v.is_boolean()) e->setProperty(k, Value::boolean(v.get<bool>()));
        }
    };

    auto mkRel = [&](const std::string& src, const std::string& tgt, const std::string& type) {
        addRelation(wg, src, tgt, type);
    };

    // ── The mine site ────────────────────────────────────────────────
    mkEntity("mine-pilbara", "site",
        base_lat, base_lon,
        {{"name", "Pilbara Iron Ore Mine"}, {"site_type", "open_pit_mine"}});

    // ── Ore seams (pit area, slightly south) ─────────────────────────
    auto [s1_lat, s1_lon] = offset(-200, -100);
    mkEntity("seam-iron-north", "site",
        s1_lat, s1_lon,
        {{"name", "Iron Seam North"}, {"site_type", "ore_body"},
         {"mineral_type", "iron_ore"}, {"total_tonnes", 50000.0}, {"remaining_tonnes", 50000.0}});

    auto [s2_lat, s2_lon] = offset(-300, 100);
    mkEntity("seam-iron-south", "site",
        s2_lat, s2_lon,
        {{"name", "Iron Seam South"}, {"site_type", "ore_body"},
         {"mineral_type", "iron_ore"}, {"total_tonnes", 30000.0}, {"remaining_tonnes", 30000.0}});

    mkRel("mine-pilbara", "seam-iron-north", "contains");
    mkRel("mine-pilbara", "seam-iron-south", "contains");

    // ── Excavators (at seams) ────────────────────────────────────────
    auto [e1_lat, e1_lon] = offset(-190, -80);
    mkEntity("excavator-01", "vehicle",
        e1_lat, e1_lon,
        {{"name", "Excavator Bravo"}, {"vehicle_type", "excavator"},
         {"status", "extracting"}, {"extraction_rate_tph", 200.0},
         {"current_load", 0.0}, {"capacity_kg", 80000.0}});

    auto [e2_lat, e2_lon] = offset(-290, 120);
    mkEntity("excavator-02", "vehicle",
        e2_lat, e2_lon,
        {{"name", "Excavator Charlie"}, {"vehicle_type", "excavator"},
         {"status", "extracting"}, {"extraction_rate_tph", 180.0},
         {"current_load", 0.0}, {"capacity_kg", 80000.0}});

    mkRel("seam-iron-north", "excavator-01", "feeds_into");
    mkRel("seam-iron-south", "excavator-02", "feeds_into");

    // ── Crushers (surface, between pit and stockpile) ────────────────
    auto [c1_lat, c1_lon] = offset(-50, 0);
    mkEntity("crusher-01", "assembly_station",
        c1_lat, c1_lon,
        {{"name", "Primary Crusher"}, {"station_type", "crusher"},
         {"status", "active"}, {"throughput", 400.0},
         {"waste_ratio", 0.3}});

    auto [c2_lat, c2_lon] = offset(-50, 200);
    mkEntity("crusher-02", "assembly_station",
        c2_lat, c2_lon,
        {{"name", "Secondary Crusher"}, {"station_type", "crusher"},
         {"status", "active"}, {"throughput", 350.0},
         {"waste_ratio", 0.35}});

    mkRel("excavator-01", "crusher-01", "feeds_into");
    mkRel("excavator-02", "crusher-02", "feeds_into");

    // ── Stockpiles (north of crushers) ───────────────────────────────
    auto [sp1_lat, sp1_lon] = offset(100, -50);
    mkEntity("stockpile-ore-a", "site",
        sp1_lat, sp1_lon,
        {{"name", "Ore Stockpile A"}, {"site_type", "stockpile"},
         {"material_type", "iron_ore"}, {"tonnes", 0.0}, {"max_tonnes", 20000.0}});

    auto [sp2_lat, sp2_lon] = offset(100, 250);
    mkEntity("stockpile-ore-b", "site",
        sp2_lat, sp2_lon,
        {{"name", "Ore Stockpile B"}, {"site_type", "stockpile"},
         {"material_type", "iron_ore"}, {"tonnes", 0.0}, {"max_tonnes", 15000.0}});

    mkRel("crusher-01", "stockpile-ore-a", "feeds_into");
    mkRel("crusher-02", "stockpile-ore-b", "feeds_into");

    // ── Waste dump ───────────────────────────────────────────────────
    auto [wd_lat, wd_lon] = offset(-400, 400);
    mkEntity("waste-dump", "site",
        wd_lat, wd_lon,
        {{"name", "Waste Rock Dump"}, {"site_type", "waste_dump"},
         {"tonnes", 0.0}, {"max_tonnes", 100000.0}});

    mkRel("crusher-01", "waste-dump", "feeds_into");
    mkRel("crusher-02", "waste-dump", "feeds_into");

    // ── Haul trucks ──────────────────────────────────────────────────
    auto [t1_lat, t1_lon] = offset(50, 50);
    mkEntity("truck-01", "vehicle",
        t1_lat, t1_lon,
        {{"name", "Haul Truck 1"}, {"vehicle_type", "haul_truck"},
         {"status", "loading"}, {"capacity_kg", 200000.0},
         {"current_load", 0.0}, {"speed_mps", 0.0}});

    auto [t2_lat, t2_lon] = offset(200, 150);
    mkEntity("truck-02", "vehicle",
        t2_lat, t2_lon,
        {{"name", "Haul Truck 2"}, {"vehicle_type", "haul_truck"},
         {"status", "in_transit"}, {"capacity_kg", 200000.0},
         {"current_load", 150000.0}, {"speed_mps", 8.0}});

    auto [t3_lat, t3_lon] = offset(350, 100);
    mkEntity("truck-03", "vehicle",
        t3_lat, t3_lon,
        {{"name", "Haul Truck 3"}, {"vehicle_type", "haul_truck"},
         {"status", "returning"}, {"capacity_kg", 200000.0},
         {"current_load", 0.0}, {"speed_mps", 12.0}});

    mkRel("stockpile-ore-a", "truck-01", "feeds_into");
    mkRel("stockpile-ore-a", "truck-02", "feeds_into");
    mkRel("stockpile-ore-b", "truck-03", "feeds_into");

    // ── Processing plant (far north) ─────────────────────────────────
    auto [pp_lat, pp_lon] = offset(500, 100);
    mkEntity("plant-processing", "assembly_station",
        pp_lat, pp_lon,
        {{"name", "Ore Processing Plant"}, {"station_type", "processing"},
         {"status", "active"}, {"throughput", 600.0}});

    mkRel("truck-01", "plant-processing", "feeds_into");
    mkRel("truck-02", "plant-processing", "feeds_into");
    mkRel("truck-03", "plant-processing", "feeds_into");

    // ── Rail loading (further north) ─────────────────────────────────
    auto [rl_lat, rl_lon] = offset(700, 50);
    mkEntity("rail-loadout", "assembly_station",
        rl_lat, rl_lon,
        {{"name", "Rail Loadout"}, {"station_type", "loading"},
         {"status", "active"}, {"throughput", 800.0}});

    mkRel("plant-processing", "rail-loadout", "feeds_into");

    // ── Port (far away — Port Hedland) ───────────────────────────────
    mkEntity("port-hedland", "site",
        -20.3107, 118.6096,
        {{"name", "Port Hedland"}, {"site_type", "port"}});

    mkRel("rail-loadout", "port-hedland", "feeds_into");

    // ── Sensors ──────────────────────────────────────────────────────
    auto [sens_lat, sens_lon] = offset(-180, -90);
    mkEntity("sensor-dust-01", "sensor",
        sens_lat, sens_lon,
        {{"name", "Dust Monitor Pit"}, {"sensor_type", "dust"},
         {"reading", 45.0}, {"unit", "ug/m3"}, {"status", "active"}});

    auto [sens2_lat, sens2_lon] = offset(110, -40);
    mkEntity("sensor-weight-01", "sensor",
        sens2_lat, sens2_lon,
        {{"name", "Stockpile Weighbridge"}, {"sensor_type", "weight"},
         {"reading", 0.0}, {"unit", "tonnes"}, {"status", "active"}});

    mkRel("seam-iron-north", "sensor-dust-01", "monitors");
    mkRel("stockpile-ore-a", "sensor-weight-01", "monitors");

    // ── Workers ──────────────────────────────────────────────────────
    auto [w1_lat, w1_lon] = offset(-150, -60);
    mkEntity("worker-01", "person",
        w1_lat, w1_lon,
        {{"name", "Sarah Chen"}, {"role", "operator"},
         {"skill", "excavation"}, {"status", "on_shift"}});

    auto [w2_lat, w2_lon] = offset(60, 60);
    mkEntity("worker-02", "person",
        w2_lat, w2_lon,
        {{"name", "James Miller"}, {"role", "driver"},
         {"skill", "haul_truck"}, {"status", "on_shift"}});

    mkRel("worker-01", "excavator-01", "assigned_to");
    mkRel("worker-02", "truck-01", "assigned_to");

    // ── Bounding boxes for stationary entities ──────────────────────
    auto setBounds = [&](const std::string& id, float dx, float dy, float dz) {
        auto* e = wg.getEntity(id);
        if (e) {
            AABB3f box;
            box.min = {-dx/2, -dy/2, 0};
            box.max = { dx/2,  dy/2, dz};
            e->bounds = box;
        }
    };
    setBounds("mine-pilbara",       800, 600, 0);     // overall site boundary
    setBounds("seam-iron-north",    120, 80,  -30);    // open pit depth
    setBounds("seam-iron-south",    100, 60,  -25);
    setBounds("crusher-01",         30,  20,  15);     // building footprint
    setBounds("crusher-02",         25,  18,  12);
    setBounds("stockpile-ore-a",    40,  40,  10);     // stockpile mound
    setBounds("stockpile-ore-b",    35,  35,  8);
    setBounds("waste-dump",         100, 80,  20);
    setBounds("plant-processing",   60,  40,  20);     // large building
    setBounds("rail-loadout",       80,  15,  10);     // long narrow facility

    // ── Additional sensors for demo ─────────────────────────────────
    auto [sv_lat, sv_lon] = offset(-280, 110);
    mkEntity("sensor-vibration-01", "sensor",
        sv_lat, sv_lon,
        {{"name", "Vibration Monitor South"}, {"sensor_type", "vibration"},
         {"reading", 2.3}, {"unit", "mm/s"}, {"status", "active"}});
    mkRel("seam-iron-south", "sensor-vibration-01", "monitors");

    auto [st_lat, st_lon] = offset(120, 260);
    mkEntity("sensor-temp-01", "sensor",
        st_lat, st_lon,
        {{"name", "Crusher Temp Monitor"}, {"sensor_type", "temperature"},
         {"reading", 62.0}, {"unit", "C"}, {"status", "active"}});
    mkRel("crusher-02", "sensor-temp-01", "monitors");

    auto [sf_lat, sf_lon] = offset(520, 110);
    mkEntity("sensor-flow-01", "sensor",
        sf_lat, sf_lon,
        {{"name", "Plant Flow Meter"}, {"sensor_type", "flow_rate"},
         {"reading", 380.0}, {"unit", "tph"}, {"status", "active"}});
    mkRel("plant-processing", "sensor-flow-01", "monitors");

    auto [sg_lat, sg_lon] = offset(710, 60);
    mkEntity("sensor-load-cell-01", "sensor",
        sg_lat, sg_lon,
        {{"name", "Rail Loadout Scale"}, {"sensor_type", "weight"},
         {"reading", 0.0}, {"unit", "tonnes"}, {"status", "active"}});
    mkRel("rail-loadout", "sensor-load-cell-01", "monitors");

    // ── Demo haul routes ────────────────────────────────────────────
    {
        HaulRoute pit_to_crusher;
        pit_to_crusher.id = "route-pit-crusher";
        pit_to_crusher.name = "Pit to Primary Crusher";
        pit_to_crusher.color = "#f97316";
        auto wp = [&](double dy, double dx) -> std::array<double,2> {
            return {base_lat + dy/111320.0, base_lon + dx/(111320.0*std::cos(base_lat*M_PI/180.0))};
        };
        pit_to_crusher.waypoints = {wp(-200,-100), wp(-180,-60), wp(-150,-30), wp(-100,0), wp(-50,0)};
        haul_routes[pit_to_crusher.id] = pit_to_crusher;

        HaulRoute stockpile_to_plant;
        stockpile_to_plant.id = "route-stockpile-plant";
        stockpile_to_plant.name = "Stockpile A to Processing";
        stockpile_to_plant.color = "#22c55e";
        stockpile_to_plant.waypoints = {wp(100,-50), wp(150,0), wp(200,20), wp(300,50), wp(400,80), wp(500,100)};
        haul_routes[stockpile_to_plant.id] = stockpile_to_plant;

        HaulRoute plant_to_rail;
        plant_to_rail.id = "route-plant-rail";
        plant_to_rail.name = "Processing to Rail Loadout";
        plant_to_rail.color = "#4a9eff";
        plant_to_rail.waypoints = {wp(500,100), wp(550,90), wp(600,70), wp(650,60), wp(700,50)};
        haul_routes[plant_to_rail.id] = plant_to_rail;

        HaulRoute south_pit_route;
        south_pit_route.id = "route-south-pit";
        south_pit_route.name = "South Pit to Secondary Crusher";
        south_pit_route.color = "#ef4444";
        south_pit_route.waypoints = {wp(-300,100), wp(-250,120), wp(-200,150), wp(-150,180), wp(-50,200)};
        haul_routes[south_pit_route.id] = south_pit_route;
    }

    // ── Intents & matching ───────────────────────────────────────────
    // Excavators offer raw material, crushers need it
    wg.createIntent("excavator-01", "raw_iron_ore", Intent::OFFER,
        json({{"type", "iron_ore"}, {"rate_tph", 200}}), json::object());
    wg.createIntent("excavator-02", "raw_iron_ore", Intent::OFFER,
        json({{"type", "iron_ore"}, {"rate_tph", 180}}), json::object());
    wg.createIntent("crusher-01", "raw_iron_ore", Intent::NEED,
        json::object(), json({{"type", "iron_ore"}, {"max_rate_tph", 400}}));
    wg.createIntent("crusher-02", "raw_iron_ore", Intent::NEED,
        json::object(), json({{"type", "iron_ore"}, {"max_rate_tph", 350}}));

    // Stockpiles offer ore, processing plant needs it
    wg.createIntent("stockpile-ore-a", "processed_ore", Intent::OFFER,
        json({{"type", "iron_ore"}}), json::object());
    wg.createIntent("plant-processing", "processed_ore", Intent::NEED,
        json::object(), json({{"type", "iron_ore"}}));

    // Match rules
    MatchRule ore_rule;
    ore_rule.resource_type = "raw_iron_ore";
    ore_rule.auto_contract = true;
    wg.addMatchRule(ore_rule);

    MatchRule processed_rule;
    processed_rule.resource_type = "processed_ore";
    processed_rule.auto_contract = true;
    wg.addMatchRule(processed_rule);

    // Workflow definitions
    {
        WorkflowDef def = workflowDefFromJson(json({
            {"name", "extraction_cycle"},
            {"steps", json::array({
                {{"name", "extracting"}},
                {{"name", "hauling_to_crusher"}},
                {{"name", "crushing"}},
                {{"name", "stockpiled"}}
            })}
        }));
        wg.addWorkflowDef(def);
    }
    {
        WorkflowDef def = workflowDefFromJson(json({
            {"name", "haulage_cycle"},
            {"steps", json::array({
                {{"name", "loading"}},
                {{"name", "in_transit"}},
                {{"name", "unloading"}},
                {{"name", "returning"}}
            })}
        }));
        wg.addWorkflowDef(def);
    }

    // Run matching to form initial contracts
    wg.runMatchingAll();

    printf("[platform] Default mining scene: %zu entities created\n",
           wg.toJson()["entities"].size());
}

// ════════════════════════════════════════════════════════════════════════════════
// §P7  MAIN — HTTP ROUTES
// ════════════════════════════════════════════════════════════════════════════════

int main() {
    auto init_start = Profiler::begin();
    initSchemaVisuals();
    registerPlatformSchemas(wg);
    Profiler::end("init:register_schemas_total", init_start);

    auto scene_start = Profiler::begin();
    setupDefaultScene(wg);
    Profiler::end("init:default_scene_total", scene_start);

    auto json_start = Profiler::begin();
    auto init_state = wg.toJson();
    Profiler::end("init:toJson", json_start);
    printf("[platform] Registered %zu schemas, %zu entities\n",
           init_state["schemas"].size(), init_state["entities"].size());

    // Start tick thread
    std::thread ticker([&]{
        while (running) {
            simulationTick(0.5f);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    });

    // Periodic perf stats print (every 30s)
    std::thread perf_printer([&]{
        while (running) {
            std::this_thread::sleep_for(std::chrono::seconds(30));
            Profiler::instance().printSummary();
        }
    });

    crow::SimpleApp app;

    // ── Serve static files ───────────────────────────────────────────
    CROW_ROUTE(app, "/")
    ([]{
        PROFILE_SCOPE("route:GET:/");
        std::ifstream f("../client/platform.html");
        if (!f.is_open()) f.open("client/platform.html");
        if (!f.is_open()) return crow::response(404, "platform.html not found");
        std::string html((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto resp = crow::response(html);
        resp.set_header("Content-Type", "text/html");
        return resp;
    });

    // ── Static assets ─────────────────────────────────────────────────
    CROW_ROUTE(app, "/assets/<path>")
    ([](const std::string& path){
        PROFILE_SCOPE("route:GET:/assets");
        if (path.find("..") != std::string::npos)
            return crow::response(403, "forbidden");

        namespace fs = std::filesystem;
        std::string filepath = "client/assets/" + path;
        if (!fs::exists(filepath)) filepath = "../client/assets/" + path;
        if (!fs::exists(filepath))
            return crow::response(404, "asset not found");

        std::ifstream f(filepath, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

        auto resp = crow::response(content);
        std::string ext = fs::path(filepath).extension().string();
        if (ext == ".svg") resp.set_header("Content-Type", "image/svg+xml");
        else if (ext == ".png") resp.set_header("Content-Type", "image/png");
        else if (ext == ".jpg" || ext == ".jpeg") resp.set_header("Content-Type", "image/jpeg");
        else if (ext == ".obj" || ext == ".mtl") resp.set_header("Content-Type", "text/plain");
        else if (ext == ".json") resp.set_header("Content-Type", "application/json");
        else resp.set_header("Content-Type", "application/octet-stream");
        resp.set_header("Cache-Control", "public, max-age=3600");
        return resp;
    });

    // ── WorldGraph state ─────────────────────────────────────────────
    CROW_ROUTE(app, "/state")
    ([]{
        PROFILE_SCOPE("route:GET:/state");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto ser_start = Profiler::begin();
        json state = wg.toJson();
        Profiler::end("wg:toJson", ser_start);
        state["tick"] = tick_count.load();
        return crow::response{state.dump()};
    });

    // ── Entity CRUD ──────────────────────────────────────────────────
    CROW_ROUTE(app, "/entity").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/entity");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string id = j["id"];
        std::string schema = j["schema"];

        auto create_start = Profiler::begin();
        wg.createEntity(id, schema);
        Profiler::end("wg:createEntity", create_start);

        if (j.contains("properties")) {
            auto props_start = Profiler::begin();
            setEntityProps(wg, id, j["properties"]);
            Profiler::end("wg:setProperties", props_start);
        }

        if (j.contains("position")) {
            auto& pos = j["position"];
            auto* e = wg.getEntity(id);
            if (e) e->position = Vec3f{pos[0].get<float>(), pos[1].get<float>(), pos[2].get<float>()};
        }

        if (j.contains("bounds")) {
            auto* e = wg.getEntity(id);
            if (e) {
                auto& b = j["bounds"];
                AABB3f box;
                box.min = {b["min"][0].get<float>(), b["min"][1].get<float>(), b["min"][2].get<float>()};
                box.max = {b["max"][0].get<float>(), b["max"][1].get<float>(), b["max"][2].get<float>()};
                e->bounds = box;
            }
        }

        return crow::response(201, json({{"id", id}, {"status", "created"}}).dump());
    });

    CROW_ROUTE(app, "/entity/<str>")
    ([](const std::string& id){
        PROFILE_SCOPE("route:GET:/entity");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "entity not found");

        json j = {{"id", e->id}, {"schema", e->schema_id},
                  {"properties", json::object()}};
        if (e->position) {
            j["position"] = {e->position->x, e->position->y, e->position->z};
        }
        if (e->bounds) {
            j["bounds"] = {{"min", {e->bounds->min.x, e->bounds->min.y, e->bounds->min.z}},
                           {"max", {e->bounds->max.x, e->bounds->max.y, e->bounds->max.z}}};
        }
        for (auto& [k, v] : e->properties) {
            if (v.type == ValueType::STRING) j["properties"][k] = v.str_val;
            else if (v.type == ValueType::NUMBER) j["properties"][k] = v.num_val;
            else if (v.type == ValueType::BOOL) j["properties"][k] = v.bool_val;
        }

        j["relations_out"] = json::array();
        auto rel_start = Profiler::begin();
        for (auto& rel : wg.relations.getRelations(id))
            j["relations_out"].push_back({{"target", rel->target_id}, {"type", rel->type}});
        Profiler::end("wg:getRelations", rel_start);

        j["intents"] = json::array();
        for (auto& intent : wg.getIntentsForEntity(id))
            j["intents"].push_back({
                {"id", intent->id},
                {"direction", intent->direction == Intent::OFFER ? "OFFER" : "NEED"},
                {"resource_type", intent->resource_type}
            });

        return crow::response{j.dump()};
    });

    CROW_ROUTE(app, "/entity/<str>").methods("DELETE"_method)
    ([](const std::string& id){
        PROFILE_SCOPE("route:DELETE:/entity");
        std::lock_guard<std::mutex> lock(wg_mtx);
        wg.removeEntity(id);
        return crow::response(200, "deleted");
    });

    CROW_ROUTE(app, "/entity/<str>/property").methods("POST"_method)
    ([](const crow::request& req, const std::string& id){
        PROFILE_SCOPE("route:POST:/entity/prop");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        setEntityProps(wg, id, j);
        return crow::response(200, "updated");
    });

    // ── Entity Bounds ───────────────────────────────────────────────
    CROW_ROUTE(app, "/entity/<str>/bounds").methods("POST"_method)
    ([](const crow::request& req, const std::string& id){
        PROFILE_SCOPE("route:POST:/entity/bounds");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "entity not found");
        auto j = json::parse(req.body);
        AABB3f box;
        box.min = {j["min"][0].get<float>(), j["min"][1].get<float>(), j["min"][2].get<float>()};
        box.max = {j["max"][0].get<float>(), j["max"][1].get<float>(), j["max"][2].get<float>()};
        e->bounds = box;
        return crow::response(200, json({{"status","ok"},
            {"bounds", {{"min", {box.min.x, box.min.y, box.min.z}},
                        {"max", {box.max.x, box.max.y, box.max.z}}}}}).dump());
    });

    CROW_ROUTE(app, "/entity/<str>/bounds").methods("DELETE"_method)
    ([](const std::string& id){
        PROFILE_SCOPE("route:DELETE:/entity/bounds");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "entity not found");
        e->bounds = std::nullopt;
        return crow::response(200, "bounds cleared");
    });

    // ── Relations ────────────────────────────────────────────────────
    CROW_ROUTE(app, "/relation").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/relation");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        addRelation(wg, j["source"], j["target"], j["type"],
                   j.value("properties", json::object()));
        return crow::response(201, "relation added");
    });

    CROW_ROUTE(app, "/relation").methods("DELETE"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:DELETE:/relation");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        wg.relations.remove(j["source"], j["target"], j["type"]);
        return crow::response(200, "relation removed");
    });

    // ── Intents & Matching ───────────────────────────────────────────
    CROW_ROUTE(app, "/intent").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/intent");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        Intent::Direction dir = (j["direction"] == "OFFER") ? Intent::OFFER : Intent::NEED;
        json prov = j.value("provisions", json::object());
        json req_j = j.value("requirements", json::object());
        wg.createIntent(j["entity_id"], j["resource_type"], dir, prov, req_j);
        return crow::response(201, "intent created");
    });

    CROW_ROUTE(app, "/match_rule").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/match_rule");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        MatchRule rule;
        rule.resource_type = j["resource_type"];
        if (j.contains("lua_scorer")) rule.lua_scorer = j["lua_scorer"];
        rule.auto_contract = j.value("auto_contract", false);
        if (j.contains("auto_workflow")) rule.workflow_def_id = j["auto_workflow"];
        wg.addMatchRule(std::move(rule));
        return crow::response(201, "match rule added");
    });

    CROW_ROUTE(app, "/match/run").methods("POST"_method)
    ([]{
        PROFILE_SCOPE("route:POST:/match/run");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto match_start = Profiler::begin();
        wg.runMatchingAll();
        Profiler::end("wg:runMatchingAll", match_start);
        return crow::response(200, "matching complete");
    });

    // ── Workflows ────────────────────────────────────────────────────
    CROW_ROUTE(app, "/workflow").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/workflow");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        WorkflowDef def = workflowDefFromJson(j);
        wg.addWorkflowDef(std::move(def));
        return crow::response(201, "workflow defined");
    });

    CROW_ROUTE(app, "/workflow/start").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/workflow/start");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string def_id = j.value("name", j.value("id", ""));
        std::string contract_id = j.value("contract_id", "");
        std::vector<std::string> participants;
        if (j.contains("participants"))
            for (auto& p : j["participants"])
                participants.push_back(p.get<std::string>());
        wg.startWorkflow(def_id, contract_id, participants);
        return crow::response(200, "workflow started");
    });

    // ── LLM Workflow Generation ──────────────────────────────────────
    CROW_ROUTE(app, "/llm/examples")
    ([]{
        PROFILE_SCOPE("route:GET:/llm/examples");
        return crow::response{getExamplePrompts().dump()};
    });

    CROW_ROUTE(app, "/llm/system_prompt")
    ([]{
        PROFILE_SCOPE("route:GET:/llm/system_prompt");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = {{"system_prompt", getLLMSystemPrompt(wg)}};
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/llm/execute").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/llm/execute");
        std::lock_guard<std::mutex> lock(wg_mtx);

        auto parse_start = Profiler::begin();
        auto j = json::parse(req.body);
        Profiler::end("llm:parse_input", parse_start);

        json operations;
        if (j.is_array())
            operations = j;
        else if (j.contains("operations"))
            operations = j["operations"];
        else
            return crow::response(400, "expected array of operations or {operations:[...]}");

        json results = executeLLMOperations(wg, operations);

        int ok = 0, err = 0;
        for (auto& r : results) {
            if (r["status"] == "ok") ok++;
            else err++;
        }

        json response = {{"results", results}, {"ok", ok}, {"errors", err}};
        return crow::response{response.dump()};
    });

    // ── OSM ──────────────────────────────────────────────────────────
    CROW_ROUTE(app, "/osm/fetch").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/osm/fetch");
        auto j = json::parse(req.body);

        double south, west, north, east;
        if (j.contains("south")) {
            south = j["south"]; west = j["west"]; north = j["north"]; east = j["east"];
        } else if (j.contains("lat")) {
            double lat = j["lat"], lon = j["lon"];
            double r_km = j.value("radius_km", 1.0);
            double dlat = r_km / 111.0;
            double dlon = r_km / (111.0 * std::cos(lat * M_PI / 180.0));
            south = lat - dlat; west = lon - dlon; north = lat + dlat; east = lon + dlon;
        } else {
            return crow::response(400, "provide bbox or lat/lon/radius_km");
        }

        OSMTile tile;
        std::ostringstream tid;
        tid << "tile_" << std::fixed << (south+north)/2 << "_" << (west+east)/2;
        tile.id = tid.str();
        tile.south = south; tile.west = west; tile.north = north; tile.east = east;
        tile.anchor = GeoAnchor::from((south+north)/2, (west+east)/2);

        std::string query = buildOverpassQuery(south, west, north, east);

        if (j.contains("data")) {
            auto parse_start = Profiler::begin();
            parseOverpassJSON(j["data"], tile);
            Profiler::end("osm:parseOverpass", parse_start);
            tile.loaded = true;

            auto proj_start = Profiler::begin();
            for (auto& [nid, node] : tile.nodes)
                node.enu = tile.anchor.toENU(node.lat, node.lon);
            Profiler::end("osm:projectENU", proj_start);

            json result = {{"tile_id", tile.id}, {"nodes", tile.nodes.size()}, {"ways", tile.ways.size()}};
            std::lock_guard<std::mutex> lock(osm_mtx);
            osm_tiles[tile.id] = std::move(tile);
            return crow::response{result.dump()};
        }

        json result = {
            {"tile_id", tile.id},
            {"overpass_query", query},
            {"bbox", {{"south", south}, {"west", west}, {"north", north}, {"east", east}}},
            {"hint", "POST Overpass JSON to /osm/load with tile_id, or client fetches directly"}
        };

        std::lock_guard<std::mutex> lock(osm_mtx);
        osm_tiles[tile.id] = std::move(tile);
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/osm/load").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/osm/load");
        auto j = json::parse(req.body);
        std::string tile_id = j["tile_id"];

        std::lock_guard<std::mutex> lock(osm_mtx);
        auto it = osm_tiles.find(tile_id);
        if (it == osm_tiles.end())
            return crow::response(404, "tile not found");

        auto& tile = it->second;

        auto parse_start = Profiler::begin();
        parseOverpassJSON(j["data"], tile);
        Profiler::end("osm:parseOverpass", parse_start);

        auto proj_start = Profiler::begin();
        for (auto& [nid, node] : tile.nodes)
            node.enu = tile.anchor.toENU(node.lat, node.lon);
        Profiler::end("osm:projectENU", proj_start);
        tile.loaded = true;

        int buildings = 0, roads = 0;
        for (auto& [wid, w] : tile.ways) {
            if (w.feature == "building") buildings++;
            else if (w.feature == "road" || w.feature == "footpath") roads++;
        }

        return crow::response{json({{"tile_id", tile_id}, {"loaded", true},
            {"nodes", tile.nodes.size()}, {"ways", tile.ways.size()},
            {"buildings", buildings}, {"roads", roads}}).dump()};
    });

    CROW_ROUTE(app, "/osm/tiles")
    ([]{
        PROFILE_SCOPE("route:GET:/osm/tiles");
        std::lock_guard<std::mutex> lock(osm_mtx);
        json result = json::array();
        for (auto& [tid, tile] : osm_tiles)
            result.push_back({{"id", tile.id}, {"loaded", tile.loaded},
                {"bbox", {{"south", tile.south}, {"west", tile.west}, {"north", tile.north}, {"east", tile.east}}}});
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/osm/tile/<str>")
    ([](const std::string& tile_id){
        PROFILE_SCOPE("route:GET:/osm/tile");
        std::lock_guard<std::mutex> lock(osm_mtx);
        auto it = osm_tiles.find(tile_id);
        if (it == osm_tiles.end()) return crow::response(404, "tile not found");
        auto& tile = it->second;
        if (!tile.loaded) return crow::response(204, "tile not loaded yet");

        auto ser_start = Profiler::begin();
        json ways_j = json::array();
        for (auto& [wid, w] : tile.ways) {
            json wj = {{"id", w.id}, {"feature", w.feature}};
            if (!w.tags.empty()) wj["tags"] = w.tags;
            if (w.feature == "building") {
                wj["height"] = w.height;
                wj["levels"] = w.levels;
            }
            json coords = json::array();
            for (auto nid : w.node_refs) {
                auto nit = tile.nodes.find(nid);
                if (nit != tile.nodes.end())
                    coords.push_back({nit->second.enu.x, nit->second.enu.y, 0.0f});
            }
            wj["coords"] = coords;
            json geo = json::array();
            for (auto nid : w.node_refs) {
                auto nit = tile.nodes.find(nid);
                if (nit != tile.nodes.end())
                    geo.push_back({nit->second.lat, nit->second.lon});
            }
            wj["geo"] = geo;
            ways_j.push_back(wj);
        }
        Profiler::end("osm:serializeWays", ser_start);

        json pois_j = json::array();
        for (auto& [nid, n] : tile.nodes) {
            if (n.tags.empty()) continue;
            if (n.tags.count("amenity") || n.tags.count("shop"))
                pois_j.push_back({{"id", n.id}, {"lat", n.lat}, {"lon", n.lon}, {"tags", n.tags}});
        }

        return crow::response{json({{"tile_id", tile_id},
            {"anchor", {{"lat", tile.anchor.origin.lat}, {"lon", tile.anchor.origin.lon}}},
            {"ways", ways_j}, {"pois", pois_j}}).dump()};
    });

    // ── Schemas listing (with visual metadata merged) ─────────────────
    CROW_ROUTE(app, "/schemas")
    ([]{
        PROFILE_SCOPE("route:GET:/schemas");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto st = wg.toJson();
        json schemas = st["schemas"];
        for (auto& [id, sj] : schemas.items()) {
            auto it = schema_visuals.find(id);
            if (it != schema_visuals.end()) {
                if (!it->second.icon_url.empty()) sj["icon"] = it->second.icon_url;
                if (!it->second.model_url.empty()) sj["model"] = it->second.model_url;
            }
        }
        return crow::response{schemas.dump()};
    });

    // ── Schema visual metadata ──────────────────────────────────────
    CROW_ROUTE(app, "/schema/<str>/visual").methods("POST"_method)
    ([](const crow::request& req, const std::string& schema_id){
        PROFILE_SCOPE("route:POST:/schema/visual");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        auto& meta = schema_visuals[schema_id];
        if (j.contains("icon")) meta.icon_url = j["icon"];
        if (j.contains("model")) meta.model_url = j["model"];
        return crow::response(200, json({{"status","ok"}}).dump());
    });

    CROW_ROUTE(app, "/schema/<str>/visual")
    ([](const std::string& schema_id){
        PROFILE_SCOPE("route:GET:/schema/visual");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto it = schema_visuals.find(schema_id);
        if (it == schema_visuals.end())
            return crow::response{json({{"icon",""},{"model",""}}).dump()};
        return crow::response{json({{"icon", it->second.icon_url},{"model", it->second.model_url}}).dump()};
    });

    // ── Schema Rule CRUD ────────────────────────────────────────────
    CROW_ROUTE(app, "/schema/<str>/rule").methods("POST"_method)
    ([](const crow::request& req, const std::string& schema_id){
        PROFILE_SCOPE("route:POST:/schema/rule");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* schema = wg.schemas.get(schema_id);
        if (!schema) return crow::response(404, "schema not found");
        auto j = json::parse(req.body);
        Rule rule = Rule::fromJson(j);
        Schema updated = *schema;
        updated.rules.push_back(rule);
        wg.schemas.update(std::move(updated));
        return crow::response(201, json({{"status","ok"},{"rule_id", rule.id}}).dump());
    });

    CROW_ROUTE(app, "/schema/<str>/rule/<str>").methods("DELETE"_method)
    ([](const std::string& schema_id, const std::string& rule_id){
        PROFILE_SCOPE("route:DELETE:/schema/rule");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* schema = wg.schemas.get(schema_id);
        if (!schema) return crow::response(404, "schema not found");
        Schema updated = *schema;
        auto& rules = updated.rules;
        rules.erase(std::remove_if(rules.begin(), rules.end(),
            [&](const Rule& r){ return r.id == rule_id; }), rules.end());
        wg.schemas.update(std::move(updated));
        return crow::response(200, json({{"status","ok"}}).dump());
    });

    // ── Flow graph ───────────────────────────────────────────────────
    CROW_ROUTE(app, "/flow_graph")
    ([](const crow::request& req){
        PROFILE_SCOPE("route:GET:/flow_graph");
        std::lock_guard<std::mutex> lock(wg_mtx);
        std::string rel_type = "feeds_into";
        auto rt = req.url_params.get("relation_type");
        if (rt) rel_type = rt;

        auto flow_start = Profiler::begin();
        auto graph = wg.getFlowGraph(rel_type, {"capacity", "current_load", "throughput"});
        Profiler::end("wg:getFlowGraph", flow_start);
        return crow::response{graph.dump()};
    });

    // ── Performance stats ────────────────────────────────────────────
    CROW_ROUTE(app, "/perf")
    ([]{
        json result = Profiler::instance().toJson();

        // Add WorldGraph stats
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto state = wg.toJson();
        result["_world"] = {
            {"entities", state.contains("entities") ? state["entities"].size() : 0},
            {"schemas", state.contains("schemas") ? state["schemas"].size() : 0},
            {"relations", state.contains("relations") ? state["relations"].size() : 0},
            {"intents", state.contains("intents") ? state["intents"].size() : 0},
            {"contracts", state.contains("contracts") ? state["contracts"].size() : 0},
            {"workflows", state.contains("workflow_instances") ? state["workflow_instances"].size() : 0},
            {"tick", tick_count.load()},
        };

        return crow::response{result.dump(2)};
    });

    CROW_ROUTE(app, "/perf/reset").methods("POST"_method)
    ([]{
        Profiler::instance().reset();
        return crow::response(200, "profiler reset");
    });

    // ══════════════════════════════════════════════════════════════════
    // NEW ROUTES — Full API surface (A1–A9)
    // ══════════════════════════════════════════════════════════════════

    // ── A1: Events ────────────────────────────────────────────────────
    CROW_ROUTE(app, "/events")
    ([](const crow::request& req){
        PROFILE_SCOPE("route:GET:/events");
        std::lock_guard<std::mutex> lock(wg_mtx);
        std::string entity_id;
        uint64_t since = 0;
        size_t limit = 50;
        auto e = req.url_params.get("entity");
        if (e) entity_id = e;
        auto s = req.url_params.get("since");
        if (s) since = std::stoull(s);
        auto l = req.url_params.get("limit");
        if (l) limit = std::stoul(l);
        auto history = wg.events.getHistory(entity_id, since);
        json result = json::array();
        size_t count = 0;
        for (auto it = history.rbegin(); it != history.rend() && count < limit; ++it, ++count)
            result.push_back((*it)->toJson());
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/event_def").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/event_def");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        EventDef def;
        def.name = j["name"];
        def.schema_id = j.value("schema_id", "");
        def.payload_schema = j.value("payload_schema", json::object());
        def.severity = j.value("severity", "info");
        wg.events.registerDef(std::move(def));
        return crow::response(201, json({{"status", "ok"}, {"name", def.name}}).dump());
    });

    CROW_ROUTE(app, "/event_defs")
    ([]{
        PROFILE_SCOPE("route:GET:/event_defs");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = json::object();
        for (auto& [name, def] : wg.events.defs)
            result[name] = def.toJson();
        return crow::response{result.dump()};
    });

    // ── A2: Spatial Triggers ──────────────────────────────────────────
    CROW_ROUTE(app, "/spatial_triggers")
    ([]{
        PROFILE_SCOPE("route:GET:/spatial_triggers");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = json::array();
        for (auto& st : wg.spatial_triggers)
            result.push_back(st.toJson());
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/spatial_trigger").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/spatial_trigger");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        auto st = SpatialTrigger::fromJson(j);
        wg.spatial_triggers.push_back(std::move(st));
        return crow::response(201, json({{"status", "ok"}}).dump());
    });

    CROW_ROUTE(app, "/spatial_trigger/<str>").methods("DELETE"_method)
    ([](const std::string& id){
        PROFILE_SCOPE("route:DELETE:/spatial_trigger");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto& triggers = wg.spatial_triggers;
        triggers.erase(std::remove_if(triggers.begin(), triggers.end(),
            [&](const SpatialTrigger& st){ return st.id == id; }), triggers.end());
        return crow::response(200, "removed");
    });

    // ── A3: Spatial Queries ───────────────────────────────────────────
    CROW_ROUTE(app, "/spatial/radius")
    ([](const crow::request& req){
        PROFILE_SCOPE("route:GET:/spatial/radius");
        std::lock_guard<std::mutex> lock(wg_mtx);
        float x = 0, y = 0, z = 0, r = 100;
        auto px = req.url_params.get("x"); if (px) x = std::stof(px);
        auto py = req.url_params.get("y"); if (py) y = std::stof(py);
        auto pz = req.url_params.get("z"); if (pz) z = std::stof(pz);
        auto pr = req.url_params.get("r"); if (pr) r = std::stof(pr);
        std::string schema_filter;
        auto ps = req.url_params.get("schema"); if (ps) schema_filter = ps;

        auto entities = wg.spatialQueryRadius(Vec3f{x, y, z}, r);
        json result = json::array();
        for (auto* e : entities) {
            if (!schema_filter.empty() && e->schema_id != schema_filter) continue;
            json ej = {{"id", e->id}, {"schema", e->schema_id}};
            if (e->position) ej["position"] = {e->position->x, e->position->y, e->position->z};
            result.push_back(ej);
        }
        return crow::response{result.dump()};
    });

    // ── A4: Channels ──────────────────────────────────────────────────
    CROW_ROUTE(app, "/entity/<str>/channels")
    ([](const std::string& id){
        PROFILE_SCOPE("route:GET:/entity/channels");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "entity not found");
        json result = json::object();
        for (auto& [name, ch] : e->channels) {
            result[name] = {
                {"direction", ch.def.direction == ChannelDirection::IN ? "in" :
                              ch.def.direction == ChannelDirection::OUT ? "out" : "both"},
                {"last_value", ch.last_value.toJson()},
                {"last_timestamp", ch.last_timestamp},
                {"history_size", ch.history.size()}
            };
        }
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/entity/<str>/channel/<str>/history")
    ([](const std::string& id, const std::string& ch_name){
        PROFILE_SCOPE("route:GET:/entity/channel/history");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto* e = wg.getEntity(id);
        if (!e) return crow::response(404, "entity not found");
        auto it = e->channels.find(ch_name);
        if (it == e->channels.end()) return crow::response(404, "channel not found");
        json result = json::array();
        for (auto& [ts, val] : it->second.history)
            result.push_back({{"timestamp", ts}, {"value", val.toJson()}});
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/entity/<str>/channel/<str>/push").methods("POST"_method)
    ([](const crow::request& req, const std::string& id, const std::string& ch_name){
        PROFILE_SCOPE("route:POST:/entity/channel/push");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string principal = j.value("principal", "");
        auto result = wg.pushChannelData(id, ch_name, jsonToValue(j["value"]), principal);
        if (result.success)
            return crow::response(200, json({{"status", "ok"}}).dump());
        else
            return crow::response(400, json({{"status", "error"}, {"message", result.error}}).dump());
    });

    // ── A5: Principals & ACL ──────────────────────────────────────────
    CROW_ROUTE(app, "/principal").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/principal");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        Principal p;
        p.id = j["id"];
        p.label = j.value("label", p.id);
        if (j.contains("grants"))
            for (auto& gj : j["grants"])
                p.grants.push_back(Principal::Grant::fromJson(gj));
        bool ok = wg.addPrincipal(p);
        if (ok) return crow::response(201, json({{"status", "ok"}, {"id", p.id}}).dump());
        else return crow::response(409, json({{"status", "error"}, {"message", "principal already exists"}}).dump());
    });

    CROW_ROUTE(app, "/principal/<str>")
    ([](const std::string& id){
        PROFILE_SCOPE("route:GET:/principal");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto it = wg.principals.find(id);
        if (it == wg.principals.end()) return crow::response(404, "principal not found");
        auto& p = it->second;
        json grants_j = json::array();
        for (auto& g : p.grants) grants_j.push_back(g.toJson());
        json result = {{"id", p.id}, {"label", p.label}, {"grants", grants_j}};
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/principal/<str>/grant").methods("POST"_method)
    ([](const crow::request& req, const std::string& id){
        PROFILE_SCOPE("route:POST:/principal/grant");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto it = wg.principals.find(id);
        if (it == wg.principals.end()) return crow::response(404, "principal not found");
        auto j = json::parse(req.body);
        it->second.grants.push_back(Principal::Grant::fromJson(j));
        return crow::response(201, json({{"status", "ok"}}).dump());
    });

    CROW_ROUTE(app, "/access/<str>/<str>")
    ([](const std::string& principal_id, const std::string& entity_id){
        PROFILE_SCOPE("route:GET:/access");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto ra = wg.resolveAccess(principal_id, entity_id);
        json result = {
            {"read_level", accessLevelName(ra.read_level)},
            {"write_scope", mutateScopeName(ra.write_scope)}
        };
        return crow::response{result.dump()};
    });

    // ── A6: Ephemeral Mutations ───────────────────────────────────────
    CROW_ROUTE(app, "/entity/<str>/ephemeral").methods("POST"_method)
    ([](const crow::request& req, const std::string& id){
        PROFILE_SCOPE("route:POST:/entity/ephemeral");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string key = j["key"];
        Value val = jsonToValue(j["value"]);
        uint64_t ttl_ms = j.value("ttl_ms", (uint64_t)30000);
        std::string principal = j.value("principal", "");
        auto result = wg.setPropertyEphemeral(principal, id, key, val, ttl_ms);
        if (result.success)
            return crow::response(200, json({{"status", "ok"}}).dump());
        else
            return crow::response(400, json({{"status", "error"}, {"message", result.error}}).dump());
    });

    CROW_ROUTE(app, "/ephemeral_mutations")
    ([]{
        PROFILE_SCOPE("route:GET:/ephemeral_mutations");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = json::array();
        for (auto& em : wg.ephemeral_mutations)
            result.push_back(em.toJson());
        return crow::response{result.dump()};
    });

    // ── A7: Contracts ─────────────────────────────────────────────────
    CROW_ROUTE(app, "/contracts")
    ([]{
        PROFILE_SCOPE("route:GET:/contracts");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = json::array();
        for (auto& [id, c] : wg.contracts)
            result.push_back(c.toJson());
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/contract/<str>")
    ([](const std::string& id){
        PROFILE_SCOPE("route:GET:/contract");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto it = wg.contracts.find(id);
        if (it == wg.contracts.end()) return crow::response(404, "contract not found");
        return crow::response{it->second.toJson().dump()};
    });

    CROW_ROUTE(app, "/contract/<str>/status").methods("POST"_method)
    ([](const crow::request& req, const std::string& id){
        PROFILE_SCOPE("route:POST:/contract/status");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string status = j["status"];
        wg.updateContractStatus(id, status);
        return crow::response(200, json({{"status", "ok"}}).dump());
    });

    // ── A8: Dataflow Pipeline ─────────────────────────────────────────
    CROW_ROUTE(app, "/dataflow")
    ([]{
        PROFILE_SCOPE("route:GET:/dataflow");
        std::lock_guard<std::mutex> lock(wg_mtx);
        return crow::response{wg.dataflow.toJson().dump()};
    });

    CROW_ROUTE(app, "/dataflow/node").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/dataflow/node");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        auto node = DataflowNode::fromJson(j);
        bool ok = wg.dataflow.addNode(std::move(node));
        if (ok) return crow::response(201, json({{"status", "ok"}}).dump());
        else return crow::response(409, json({{"status", "error"}, {"message", "node exists or invalid"}}).dump());
    });

    CROW_ROUTE(app, "/dataflow/edge").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/dataflow/edge");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        auto edge = DataflowEdge::fromJson(j);
        bool ok = wg.dataflow.addEdge(std::move(edge));
        if (ok) return crow::response(201, json({{"status", "ok"}}).dump());
        else return crow::response(409, json({{"status", "error"}, {"message", "edge exists or nodes not found"}}).dump());
    });

    CROW_ROUTE(app, "/dataflow/node/<str>").methods("DELETE"_method)
    ([](const std::string& id){
        PROFILE_SCOPE("route:DELETE:/dataflow/node");
        std::lock_guard<std::mutex> lock(wg_mtx);
        bool ok = wg.dataflow.nodes.erase(id) > 0;
        if (ok) {
            // Remove edges referencing this node
            std::vector<std::string> to_remove;
            for (auto& [eid, edge] : wg.dataflow.edges)
                if (edge.source_node_id == id || edge.target_node_id == id)
                    to_remove.push_back(eid);
            for (auto& eid : to_remove) wg.dataflow.edges.erase(eid);
            wg.dataflow.outgoing.erase(id);
            wg.dataflow.incoming.erase(id);
            return crow::response(200, "removed");
        }
        return crow::response(404, "node not found");
    });

    // ── Haul Routes ───────────────────────────────────────────────────
    CROW_ROUTE(app, "/routes")
    ([]{
        PROFILE_SCOPE("route:GET:/routes");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json result = json::array();
        for (auto& [id, r] : haul_routes) result.push_back(r.toJson());
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/route").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/route");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        auto route = HaulRoute::fromJson(j);
        haul_routes[route.id] = route;
        return crow::response(201, json({{"status","ok"},{"id", route.id}}).dump());
    });

    CROW_ROUTE(app, "/route/<str>").methods("DELETE"_method)
    ([](const std::string& id){
        PROFILE_SCOPE("route:DELETE:/route");
        std::lock_guard<std::mutex> lock(wg_mtx);
        haul_routes.erase(id);
        return crow::response(200, "route deleted");
    });

    // ── Report Generation ──────────────────────────────────────────
    CROW_ROUTE(app, "/report")
    ([]{
        PROFILE_SCOPE("route:GET:/report");
        std::lock_guard<std::mutex> lock(wg_mtx);

        json report;
        report["timestamp"] = now_ms();
        report["tick"] = tick_count.load();

        // Production stats
        double total_extracted = 0, total_processed = 0, total_waste = 0;
        double total_remaining = 0;
        int active_vehicles = 0, idle_vehicles = 0;
        int active_sensors = 0;
        json vehicle_stats = json::array();
        json sensor_readings = json::array();
        json stockpile_levels = json::array();

        for (auto& [id, entity] : wg.entities.entities) {
            auto& p = entity.properties;
            auto getN = [&](const std::string& k) -> double {
                auto it = p.find(k);
                return (it != p.end()) ? it->second.num_val : 0;
            };
            auto getS = [&](const std::string& k) -> std::string {
                auto it = p.find(k);
                return (it != p.end()) ? it->second.str_val : "";
            };

            if (entity.schema_id == "vehicle") {
                std::string status = getS("status");
                if (status == "extracting" || status == "in_transit" || status == "loading")
                    active_vehicles++;
                else idle_vehicles++;
                vehicle_stats.push_back({
                    {"id", id}, {"name", getS("name")}, {"status", status},
                    {"type", getS("vehicle_type")},
                    {"current_load", getN("current_load")},
                    {"capacity_kg", getN("capacity_kg")},
                    {"utilization", getN("capacity_kg") > 0 ? getN("current_load") / getN("capacity_kg") * 100 : 0}
                });
                total_extracted += getN("current_load");
            }
            else if (entity.schema_id == "assembly_station") {
                total_processed += getN("processed_total");
            }
            else if (entity.schema_id == "site") {
                std::string st = getS("site_type");
                if (st == "ore_body") total_remaining += getN("remaining_tonnes");
                else if (st == "stockpile") {
                    stockpile_levels.push_back({
                        {"id", id}, {"name", getS("name")},
                        {"tonnes", getN("tonnes")}, {"max_tonnes", getN("max_tonnes")},
                        {"fill_pct", getN("max_tonnes") > 0 ? getN("tonnes") / getN("max_tonnes") * 100 : 0}
                    });
                }
                else if (st == "waste_dump") total_waste += getN("tonnes");
            }
            else if (entity.schema_id == "sensor") {
                active_sensors++;
                sensor_readings.push_back({
                    {"id", id}, {"name", getS("name")}, {"type", getS("sensor_type")},
                    {"reading", getN("reading")}, {"unit", getS("unit")}, {"status", getS("status")}
                });
            }
        }

        report["production"] = {
            {"total_remaining_ore", total_remaining},
            {"total_processed", total_processed},
            {"total_waste", total_waste},
            {"recovery_rate", total_processed > 0 ? (total_processed / (total_processed + total_waste)) * 100 : 0}
        };
        report["fleet"] = {
            {"active", active_vehicles}, {"idle", idle_vehicles},
            {"total", active_vehicles + idle_vehicles},
            {"utilization_pct", (active_vehicles + idle_vehicles) > 0 ?
                (double)active_vehicles / (active_vehicles + idle_vehicles) * 100 : 0},
            {"vehicles", vehicle_stats}
        };
        report["sensors"] = {{"active", active_sensors}, {"readings", sensor_readings}};
        report["stockpiles"] = stockpile_levels;
        report["routes"] = json::array();
        for (auto& [id, r] : haul_routes)
            report["routes"].push_back({{"id", id}, {"name", r.name}, {"waypoints", r.waypoints.size()}});

        return crow::response{report.dump(2)};
    });

    // ── A9: Save / Load ──────────────────────────────────────────────
    CROW_ROUTE(app, "/save").methods("POST"_method)
    ([]{
        PROFILE_SCOPE("route:POST:/save");
        std::lock_guard<std::mutex> lock(wg_mtx);
        json state = wg.toJson();
        state["tick"] = tick_count.load();
        // Include schema visual metadata
        json sv = json::object();
        for (auto& [id, meta] : schema_visuals)
            sv[id] = {{"icon", meta.icon_url}, {"model", meta.model_url}};
        state["schema_visuals"] = sv;
        json hr = json::object();
        for (auto& [id, r] : haul_routes) hr[id] = r.toJson();
        state["haul_routes"] = hr;
        auto resp = crow::response{state.dump(2)};
        resp.set_header("Content-Type", "application/json");
        resp.set_header("Content-Disposition", "attachment; filename=\"surds_state.json\"");
        return resp;
    });

    CROW_ROUTE(app, "/load").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/load");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        // Reset world graph, re-register schemas, then load state
        wg.~WorldGraph();
        new (&wg) WorldGraph();
        registerPlatformSchemas(wg);
        wg.fromJson(j);
        if (j.contains("tick")) tick_count = j["tick"].get<uint64_t>();
        // Restore schema visual metadata
        initSchemaVisuals();
        if (j.contains("schema_visuals")) {
            for (auto& [id, vj] : j["schema_visuals"].items())
                schema_visuals[id] = {vj.value("icon",""), vj.value("model","")};
        }
        haul_routes.clear();
        if (j.contains("haul_routes")) {
            for (auto& [id, rj] : j["haul_routes"].items())
                haul_routes[id] = HaulRoute::fromJson(rj);
        }
        return crow::response(200, json({{"status", "ok"},
            {"entities", wg.toJson()["entities"].size()}}).dump());
    });

    CROW_ROUTE(app, "/scenarios")
    ([]{
        PROFILE_SCOPE("route:GET:/scenarios");
        json result = json::array();
        namespace fs = std::filesystem;
        std::string dir = "server/scenarios";
        if (!fs::exists(dir)) dir = "../server/scenarios";
        if (fs::exists(dir)) {
            for (auto& entry : fs::directory_iterator(dir)) {
                if (entry.path().extension() == ".json")
                    result.push_back(entry.path().stem().string());
            }
        }
        return crow::response{result.dump()};
    });

    CROW_ROUTE(app, "/scenario/save").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/scenario/save");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string name = j["name"];
        namespace fs = std::filesystem;
        std::string dir = "server/scenarios";
        if (!fs::exists(dir)) dir = "../server/scenarios";
        fs::create_directories(dir);
        std::string path = dir + "/" + name + ".json";
        json state = wg.toJson();
        state["tick"] = tick_count.load();
        json sv = json::object();
        for (auto& [id, meta] : schema_visuals)
            sv[id] = {{"icon", meta.icon_url}, {"model", meta.model_url}};
        state["schema_visuals"] = sv;
        json hr = json::object();
        for (auto& [id, r] : haul_routes) hr[id] = r.toJson();
        state["haul_routes"] = hr;
        std::ofstream out(path);
        out << state.dump(2);
        out.close();
        return crow::response(200, json({{"status", "ok"}, {"path", path}}).dump());
    });

    CROW_ROUTE(app, "/scenario/load").methods("POST"_method)
    ([](const crow::request& req){
        PROFILE_SCOPE("route:POST:/scenario/load");
        std::lock_guard<std::mutex> lock(wg_mtx);
        auto j = json::parse(req.body);
        std::string name = j["name"];
        namespace fs = std::filesystem;
        std::string dir = "server/scenarios";
        if (!fs::exists(dir)) dir = "../server/scenarios";
        std::string path = dir + "/" + name + ".json";
        std::ifstream in(path);
        if (!in.is_open()) return crow::response(404, "scenario not found");
        json state = json::parse(in);
        in.close();
        wg.~WorldGraph();
        new (&wg) WorldGraph();
        registerPlatformSchemas(wg);
        wg.fromJson(state);
        if (state.contains("tick")) tick_count = state["tick"].get<uint64_t>();
        initSchemaVisuals();
        if (state.contains("schema_visuals")) {
            for (auto& [id, vj] : state["schema_visuals"].items())
                schema_visuals[id] = {vj.value("icon",""), vj.value("model","")};
        }
        haul_routes.clear();
        if (state.contains("haul_routes")) {
            for (auto& [id, rj] : state["haul_routes"].items())
                haul_routes[id] = HaulRoute::fromJson(rj);
        }
        return crow::response(200, json({{"status", "ok"},
            {"entities", wg.toJson()["entities"].size()}}).dump());
    });

    // ── Reset ────────────────────────────────────────────────────────
    CROW_ROUTE(app, "/reset").methods("POST"_method)
    ([]{
        PROFILE_SCOPE("route:POST:/reset");
        std::lock_guard<std::mutex> lock(wg_mtx);
        wg.~WorldGraph();
        new (&wg) WorldGraph();
        registerPlatformSchemas(wg);
        initSchemaVisuals();
        haul_routes.clear();
        tick_count = 0;
        Profiler::instance().reset();
        return crow::response(200, "world reset");
    });

    printf("[platform] Starting server on :9090\n");
    printf("[platform] Open http://localhost:9090 in your browser\n");
    printf("[platform] Performance stats: http://localhost:9090/perf\n");
    printf("[platform] Perf summary prints to stderr every 30s\n");
    app.port(9090).multithreaded().run();

    running = false;
    ticker.join();
    perf_printer.join();
    return 0;
}
