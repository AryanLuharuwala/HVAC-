// ════════════════════════════════════════════════════════════════════════════════
// Surds World Model — Declarative Entity/Schema/Dataflow Graph Engine
// ════════════════════════════════════════════════════════════════════════════════
//
// A programmable world abstraction where:
// - Physical entities are defined by schemas at runtime (not compiled)
// - Data flows through a reactive dataflow graph
// - The world model is the brain — agents are dumb
// - Spatial triggers push context to agents (collision warnings, traffic info)
// - External services (ML, SLAM) are called via HTTP pipeline nodes
// - Lua scripting for reactive rules
//
// Dependencies: nlohmann/json, C++17
// Optional: Lua 5.4 + sol2 (guarded by HAS_LUA)

#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <optional>
#include <functional>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <chrono>
#include <mutex>
#include <sstream>
#include <queue>
#include <regex>
#include <cassert>

#ifdef HAS_LUA
extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}
#endif

using json = nlohmann::json;

// Minimal vec3/quat — no Eigen dependency, pure data
struct Vec3f { float x = 0, y = 0, z = 0; };
struct Quatf { float w = 1, x = 0, y = 0, z = 0; };

inline float vec3_distance(const Vec3f& a, const Vec3f& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}

inline float vec3_dot(const Vec3f& a, const Vec3f& b) {
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

inline Vec3f vec3_sub(const Vec3f& a, const Vec3f& b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}

inline Vec3f vec3_add(const Vec3f& a, const Vec3f& b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}

inline Vec3f vec3_scale(const Vec3f& v, float s) {
    return {v.x * s, v.y * s, v.z * s};
}

inline float vec3_length(const Vec3f& v) {
    return std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z);
}

inline Vec3f vec3_normalize(const Vec3f& v) {
    float l = vec3_length(v);
    if (l < 1e-8f) return {0, 0, 0};
    return {v.x / l, v.y / l, v.z / l};
}

// Axis-aligned bounding box
struct AABB3f {
    Vec3f min{1e18f, 1e18f, 1e18f};
    Vec3f max{-1e18f, -1e18f, -1e18f};

    void expand(const Vec3f& p) {
        min.x = std::min(min.x, p.x); min.y = std::min(min.y, p.y); min.z = std::min(min.z, p.z);
        max.x = std::max(max.x, p.x); max.y = std::max(max.y, p.y); max.z = std::max(max.z, p.z);
    }

    Vec3f center() const {
        return {(min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f, (min.z + max.z) * 0.5f};
    }

    Vec3f dimensions() const {
        return {max.x - min.x, max.y - min.y, max.z - min.z};
    }

    bool contains(const Vec3f& p) const {
        return p.x >= min.x && p.x <= max.x &&
               p.y >= min.y && p.y <= max.y &&
               p.z >= min.z && p.z <= max.z;
    }

    bool intersectsSphere(const Vec3f& center, float radius) const {
        float dx = std::max(0.0f, std::max(min.x - center.x, center.x - max.x));
        float dy = std::max(0.0f, std::max(min.y - center.y, center.y - max.y));
        float dz = std::max(0.0f, std::max(min.z - center.z, center.z - max.z));
        return dx*dx + dy*dy + dz*dz <= radius*radius;
    }
};

inline uint64_t now_ms() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

// ════════════════════════════════════════════════════════════════════════════════
// §1  VALUE SYSTEM — TAGGED UNION
// ════════════════════════════════════════════════════════════════════════════════

enum class ValueType : uint8_t {
    NIL,
    STRING,
    NUMBER,
    BOOL,
    VEC3,
    QUAT,
    JSON_VAL,      // arbitrary nested JSON
    BLOB,          // binary data as base64 string
    ENTITY_REF,    // reference to another entity by ID
    TIMESTAMP      // uint64 epoch ms
};

const char* valueTypeName(ValueType t) {
    switch (t) {
        case ValueType::NIL:        return "nil";
        case ValueType::STRING:     return "string";
        case ValueType::NUMBER:     return "number";
        case ValueType::BOOL:       return "bool";
        case ValueType::VEC3:       return "vec3";
        case ValueType::QUAT:       return "quat";
        case ValueType::JSON_VAL:   return "json";
        case ValueType::BLOB:       return "blob";
        case ValueType::ENTITY_REF: return "entity_ref";
        case ValueType::TIMESTAMP:  return "timestamp";
    }
    return "unknown";
}

ValueType valueTypeFromString(const std::string& s) {
    if (s == "string")     return ValueType::STRING;
    if (s == "number")     return ValueType::NUMBER;
    if (s == "bool")       return ValueType::BOOL;
    if (s == "vec3")       return ValueType::VEC3;
    if (s == "quat")       return ValueType::QUAT;
    if (s == "json")       return ValueType::JSON_VAL;
    if (s == "blob")       return ValueType::BLOB;
    if (s == "entity_ref") return ValueType::ENTITY_REF;
    if (s == "timestamp")  return ValueType::TIMESTAMP;
    return ValueType::NIL;
}

struct Value {
    ValueType type = ValueType::NIL;

    std::string  str_val;
    double       num_val = 0.0;
    bool         bool_val = false;
    Vec3f        vec3_val;
    Quatf        quat_val;
    json         json_val;
    uint64_t     ts_val = 0;

    // Constructors
    Value() = default;
    static Value nil()                     { return {}; }
    static Value string(const std::string& s) { Value v; v.type = ValueType::STRING;  v.str_val = s; return v; }
    static Value number(double n)          { Value v; v.type = ValueType::NUMBER;  v.num_val = n; return v; }
    static Value boolean(bool b)           { Value v; v.type = ValueType::BOOL;    v.bool_val = b; return v; }
    static Value vec3(float x, float y, float z) { Value v; v.type = ValueType::VEC3; v.vec3_val = {x, y, z}; return v; }
    static Value vec3(const Vec3f& p)      { Value v; v.type = ValueType::VEC3;    v.vec3_val = p; return v; }
    static Value quat(float w, float x, float y, float z) { Value v; v.type = ValueType::QUAT; v.quat_val = {w, x, y, z}; return v; }
    static Value jsonVal(const json& j)    { Value v; v.type = ValueType::JSON_VAL; v.json_val = j; return v; }
    static Value blob(const std::string& b64) { Value v; v.type = ValueType::BLOB;  v.str_val = b64; return v; }
    static Value entityRef(const std::string& id) { Value v; v.type = ValueType::ENTITY_REF; v.str_val = id; return v; }
    static Value timestamp(uint64_t ts)    { Value v; v.type = ValueType::TIMESTAMP; v.ts_val = ts; return v; }

    bool isNil() const { return type == ValueType::NIL; }

    double asNumber() const {
        if (type == ValueType::NUMBER) return num_val;
        if (type == ValueType::TIMESTAMP) return static_cast<double>(ts_val);
        return 0.0;
    }

    json toJson() const {
        json j;
        j["type"] = valueTypeName(type);
        switch (type) {
            case ValueType::NIL:        j["value"] = nullptr; break;
            case ValueType::STRING:     j["value"] = str_val; break;
            case ValueType::NUMBER:     j["value"] = num_val; break;
            case ValueType::BOOL:       j["value"] = bool_val; break;
            case ValueType::VEC3:       j["value"] = {vec3_val.x, vec3_val.y, vec3_val.z}; break;
            case ValueType::QUAT:       j["value"] = {quat_val.w, quat_val.x, quat_val.y, quat_val.z}; break;
            case ValueType::JSON_VAL:   j["value"] = json_val; break;
            case ValueType::BLOB:       j["value"] = str_val; break;
            case ValueType::ENTITY_REF: j["value"] = str_val; break;
            case ValueType::TIMESTAMP:  j["value"] = ts_val; break;
        }
        return j;
    }

    static Value fromJson(const json& j) {
        ValueType t = valueTypeFromString(j.value("type", "nil"));
        switch (t) {
            case ValueType::NIL:        return nil();
            case ValueType::STRING:     return string(j["value"].get<std::string>());
            case ValueType::NUMBER:     return number(j["value"].get<double>());
            case ValueType::BOOL:       return boolean(j["value"].get<bool>());
            case ValueType::VEC3:       { auto& v = j["value"]; return vec3(v[0], v[1], v[2]); }
            case ValueType::QUAT:       { auto& v = j["value"]; return quat(v[0], v[1], v[2], v[3]); }
            case ValueType::JSON_VAL:   return jsonVal(j["value"]);
            case ValueType::BLOB:       return blob(j["value"].get<std::string>());
            case ValueType::ENTITY_REF: return entityRef(j["value"].get<std::string>());
            case ValueType::TIMESTAMP:  return timestamp(j["value"].get<uint64_t>());
        }
        return nil();
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §2  PROPERTY DEFINITIONS & CONSTRAINTS
// ════════════════════════════════════════════════════════════════════════════════

struct PropertyDef {
    std::string name;
    ValueType type;
    bool required = false;
    Value default_value;
    json constraints;  // optional: {"min":0, "max":100}, {"enum":["a","b"]}, {"regex":"^[A-Z]+$"}

    bool validate(const Value& v) const {
        if (v.type != type && !v.isNil()) return false;
        if (constraints.is_null() || constraints.empty()) return true;

        if (type == ValueType::NUMBER && v.type == ValueType::NUMBER) {
            if (constraints.contains("min") && v.num_val < constraints["min"].get<double>())
                return false;
            if (constraints.contains("max") && v.num_val > constraints["max"].get<double>())
                return false;
        }
        if (type == ValueType::STRING && v.type == ValueType::STRING) {
            if (constraints.contains("enum")) {
                bool found = false;
                for (auto& opt : constraints["enum"])
                    if (opt.get<std::string>() == v.str_val) { found = true; break; }
                if (!found) return false;
            }
            if (constraints.contains("regex")) {
                std::regex re(constraints["regex"].get<std::string>());
                if (!std::regex_match(v.str_val, re)) return false;
            }
            if (constraints.contains("min_length") && v.str_val.size() < constraints["min_length"].get<size_t>())
                return false;
            if (constraints.contains("max_length") && v.str_val.size() > constraints["max_length"].get<size_t>())
                return false;
        }
        return true;
    }

    json toJson() const {
        json j = {{"name", name}, {"type", valueTypeName(type)}, {"required", required}};
        if (!default_value.isNil()) j["default"] = default_value.toJson();
        if (!constraints.is_null()) j["constraints"] = constraints;
        return j;
    }

    static PropertyDef fromJson(const json& j) {
        PropertyDef pd;
        pd.name = j["name"];
        pd.type = valueTypeFromString(j["type"]);
        pd.required = j.value("required", false);
        if (j.contains("default")) pd.default_value = Value::fromJson(j["default"]);
        if (j.contains("constraints")) pd.constraints = j["constraints"];
        return pd;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §3  SCHEMA & SCHEMA REGISTRY
// ════════════════════════════════════════════════════════════════════════════════

enum class ChannelDirection : uint8_t { IN, OUT, BOTH };

struct ChannelDef {
    std::string name;
    ChannelDirection direction = ChannelDirection::IN;
    json data_schema;          // JSON schema describing accepted payload shape
    std::string pipeline_id;   // which dataflow node processes this channel's data

    json toJson() const {
        return {{"name", name},
                {"direction", direction == ChannelDirection::IN ? "in" :
                              direction == ChannelDirection::OUT ? "out" : "both"},
                {"data_schema", data_schema},
                {"pipeline_id", pipeline_id}};
    }

    static ChannelDef fromJson(const json& j) {
        ChannelDef cd;
        cd.name = j["name"];
        std::string d = j.value("direction", "in");
        if (d == "out")       cd.direction = ChannelDirection::OUT;
        else if (d == "both") cd.direction = ChannelDirection::BOTH;
        else                  cd.direction = ChannelDirection::IN;
        cd.data_schema = j.value("data_schema", json::object());
        cd.pipeline_id = j.value("pipeline_id", "");
        return cd;
    }
};

// Forward declaration
struct Rule;

struct Schema {
    std::string id;
    std::string label;
    std::vector<PropertyDef> properties;
    std::vector<std::string> traits;            // "spatial", "mobile", "container", "stationary"
    std::vector<std::string> allowed_children;  // schema IDs that can be children
    std::vector<ChannelDef> channels;
    std::vector<Rule> rules;
    json access_policy_json;                    // raw AccessPolicy JSON, resolved by WorldGraph

    bool hasTrait(const std::string& trait) const {
        for (auto& t : traits) if (t == trait) return true;
        return false;
    }

    const PropertyDef* findProperty(const std::string& name) const {
        for (auto& p : properties) if (p.name == name) return &p;
        return nullptr;
    }

    const ChannelDef* findChannel(const std::string& name) const {
        for (auto& c : channels) if (c.name == name) return &c;
        return nullptr;
    }

    json toJson() const;
    static Schema fromJson(const json& j);
};

class SchemaRegistry {
public:
    std::unordered_map<std::string, Schema> schemas;

    bool add(Schema s) {
        if (schemas.count(s.id)) return false;
        schemas[s.id] = std::move(s);
        return true;
    }

    bool update(Schema s) {
        schemas[s.id] = std::move(s);
        return true;
    }

    const Schema* get(const std::string& id) const {
        auto it = schemas.find(id);
        return it != schemas.end() ? &it->second : nullptr;
    }

    bool remove(const std::string& id) {
        return schemas.erase(id) > 0;
    }

    json toJson() const {
        json j = json::object();
        for (auto& [id, s] : schemas) j[id] = s.toJson();
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §4  ENTITY & ENTITY STORE
// ════════════════════════════════════════════════════════════════════════════════

struct Channel {
    ChannelDef def;
    Value last_value;
    uint64_t last_timestamp = 0;
    std::deque<std::pair<uint64_t, Value>> history;
    size_t max_history = 1000;

    void push(const Value& v, uint64_t ts) {
        last_value = v;
        last_timestamp = ts;
        history.push_back({ts, v});
        while (history.size() > max_history)
            history.pop_front();
    }
};

struct Entity {
    std::string id;
    std::string schema_id;
    std::string parent_id;
    std::string owner_principal;  // principal that created/owns this entity

    std::unordered_map<std::string, Value> properties;

    // Spatial (optional)
    std::optional<Vec3f> position;
    std::optional<Quatf> orientation;
    std::optional<Vec3f> velocity;   // for path projection
    std::optional<AABB3f> bounds;    // spatial extent (buildings, zones)

    // Runtime
    std::unordered_map<std::string, Channel> channels;
    std::vector<std::string> children;
    uint64_t created_at = 0;
    uint64_t updated_at = 0;

    // Pending output data to be delivered to the agent
    std::deque<std::pair<std::string, Value>> output_queue;  // channel_name → value

    void setProperty(const std::string& key, Value val) {
        properties[key] = std::move(val);
        updated_at = now_ms();
    }

    Value getProperty(const std::string& key) const {
        auto it = properties.find(key);
        return it != properties.end() ? it->second : Value::nil();
    }

    bool hasProperty(const std::string& key) const {
        return properties.count(key) > 0;
    }

    void pushOutput(const std::string& channel_name, Value val) {
        output_queue.push_back({channel_name, std::move(val)});
    }

    json toJson() const {
        json j = {{"id", id}, {"schema_id", schema_id}, {"parent_id", parent_id},
                  {"owner_principal", owner_principal},
                  {"created_at", created_at}, {"updated_at", updated_at}};

        json props = json::object();
        for (auto& [k, v] : properties) props[k] = v.toJson();
        j["properties"] = props;

        if (position) j["position"] = {position->x, position->y, position->z};
        if (orientation) j["orientation"] = {orientation->w, orientation->x, orientation->y, orientation->z};
        if (velocity) j["velocity"] = {velocity->x, velocity->y, velocity->z};
        if (bounds) j["bounds"] = {
            {"min", {bounds->min.x, bounds->min.y, bounds->min.z}},
            {"max", {bounds->max.x, bounds->max.y, bounds->max.z}}
        };

        j["children"] = children;

        json ch = json::object();
        for (auto& [name, chan] : channels) {
            ch[name] = {{"last_timestamp", chan.last_timestamp},
                        {"history_size", chan.history.size()}};
            if (!chan.last_value.isNil())
                ch[name]["last_value"] = chan.last_value.toJson();
        }
        j["channels"] = ch;

        return j;
    }
};

class EntityStore {
public:
    std::unordered_map<std::string, Entity> entities;

    // Index: schema_id → entity IDs
    std::unordered_map<std::string, std::vector<std::string>> by_schema;

    // Index: parent_id → child entity IDs
    std::unordered_map<std::string, std::vector<std::string>> by_parent;

    Entity* create(const std::string& id, const std::string& schema_id,
                   const std::string& parent_id, const Schema& schema) {
        if (entities.count(id)) return nullptr;

        Entity e;
        e.id = id;
        e.schema_id = schema_id;
        e.parent_id = parent_id;
        e.created_at = now_ms();
        e.updated_at = e.created_at;

        // Apply default property values
        for (auto& pd : schema.properties)
            if (!pd.default_value.isNil())
                e.properties[pd.name] = pd.default_value;

        // Create channels from schema
        for (auto& cd : schema.channels) {
            Channel ch;
            ch.def = cd;
            e.channels[cd.name] = std::move(ch);
        }

        // Register in parent
        if (!parent_id.empty()) {
            auto pit = entities.find(parent_id);
            if (pit != entities.end())
                pit->second.children.push_back(id);
            by_parent[parent_id].push_back(id);
        }

        by_schema[schema_id].push_back(id);
        entities[id] = std::move(e);
        return &entities[id];
    }

    Entity* get(const std::string& id) {
        auto it = entities.find(id);
        return it != entities.end() ? &it->second : nullptr;
    }

    const Entity* get(const std::string& id) const {
        auto it = entities.find(id);
        return it != entities.end() ? &it->second : nullptr;
    }

    bool remove(const std::string& id) {
        auto it = entities.find(id);
        if (it == entities.end()) return false;

        auto& e = it->second;

        // Remove from parent's children
        if (!e.parent_id.empty()) {
            auto pit = entities.find(e.parent_id);
            if (pit != entities.end()) {
                auto& pc = pit->second.children;
                pc.erase(std::remove(pc.begin(), pc.end(), id), pc.end());
            }
            auto& bp = by_parent[e.parent_id];
            bp.erase(std::remove(bp.begin(), bp.end(), id), bp.end());
        }

        // Remove from schema index
        auto& bs = by_schema[e.schema_id];
        bs.erase(std::remove(bs.begin(), bs.end(), id), bs.end());

        // Recursively remove children
        auto children_copy = e.children;
        for (auto& cid : children_copy) remove(cid);

        entities.erase(it);
        return true;
    }

    std::vector<Entity*> queryBySchema(const std::string& schema_id) {
        std::vector<Entity*> result;
        auto it = by_schema.find(schema_id);
        if (it != by_schema.end())
            for (auto& eid : it->second)
                if (auto* e = get(eid))
                    result.push_back(e);
        return result;
    }

    std::vector<Entity*> queryByParent(const std::string& parent_id) {
        std::vector<Entity*> result;
        auto it = by_parent.find(parent_id);
        if (it != by_parent.end())
            for (auto& eid : it->second)
                if (auto* e = get(eid))
                    result.push_back(e);
        return result;
    }

    // Ancestry chain (self → parent → grandparent → ...)
    std::vector<const Entity*> ancestry(const std::string& id) const {
        std::vector<const Entity*> chain;
        const Entity* e = get(id);
        while (e) {
            chain.push_back(e);
            if (e->parent_id.empty()) break;
            e = get(e->parent_id);
        }
        return chain;
    }

    // All descendants matching a schema filter
    std::vector<Entity*> descendants(const std::string& id, const std::string& schema_filter = "") {
        std::vector<Entity*> result;
        std::queue<std::string> q;
        q.push(id);
        while (!q.empty()) {
            auto cur = q.front(); q.pop();
            auto* e = get(cur);
            if (!e) continue;
            if (cur != id && (schema_filter.empty() || e->schema_id == schema_filter))
                result.push_back(e);
            for (auto& cid : e->children)
                q.push(cid);
        }
        return result;
    }

    json toJson() const {
        json j = json::object();
        for (auto& [id, e] : entities) j[id] = e.toJson();
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §5  SPATIAL INDEX — HASH GRID
// ════════════════════════════════════════════════════════════════════════════════
// Fast spatial queries on entities with positions. Grid cell size is tunable.

class SpatialIndex {
    float cell_size;

    struct CellKey {
        int32_t x, y, z;
        bool operator==(const CellKey& o) const { return x == o.x && y == o.y && z == o.z; }
    };

    struct CellHash {
        size_t operator()(const CellKey& k) const {
            size_t h = std::hash<int32_t>{}(k.x);
            h ^= std::hash<int32_t>{}(k.y) + 0x9e3779b9 + (h << 6) + (h >> 2);
            h ^= std::hash<int32_t>{}(k.z) + 0x9e3779b9 + (h << 6) + (h >> 2);
            return h;
        }
    };

    std::unordered_map<CellKey, std::vector<std::string>, CellHash> grid;
    std::unordered_map<std::string, CellKey> entity_cell;  // current cell per entity

    CellKey cellFor(const Vec3f& p) const {
        return {static_cast<int32_t>(std::floor(p.x / cell_size)),
                static_cast<int32_t>(std::floor(p.y / cell_size)),
                static_cast<int32_t>(std::floor(p.z / cell_size))};
    }

public:
    SpatialIndex(float cs = 50.0f) : cell_size(cs) {}

    void update(const std::string& entity_id, const Vec3f& pos) {
        CellKey new_cell = cellFor(pos);

        auto it = entity_cell.find(entity_id);
        if (it != entity_cell.end()) {
            if (it->second == new_cell) return;  // same cell
            // Remove from old cell
            auto& old_vec = grid[it->second];
            old_vec.erase(std::remove(old_vec.begin(), old_vec.end(), entity_id), old_vec.end());
        }

        grid[new_cell].push_back(entity_id);
        entity_cell[entity_id] = new_cell;
    }

    void remove(const std::string& entity_id) {
        auto it = entity_cell.find(entity_id);
        if (it == entity_cell.end()) return;
        auto& vec = grid[it->second];
        vec.erase(std::remove(vec.begin(), vec.end(), entity_id), vec.end());
        entity_cell.erase(it);
    }

    // Find all entity IDs within radius of a point
    std::vector<std::string> queryRadius(const Vec3f& center, float radius,
                                          const EntityStore& store) const {
        std::vector<std::string> result;
        int r_cells = static_cast<int>(std::ceil(radius / cell_size));
        CellKey cc = cellFor(center);

        for (int dx = -r_cells; dx <= r_cells; ++dx)
            for (int dy = -r_cells; dy <= r_cells; ++dy)
                for (int dz = -r_cells; dz <= r_cells; ++dz) {
                    CellKey key{cc.x + dx, cc.y + dy, cc.z + dz};
                    auto it = grid.find(key);
                    if (it == grid.end()) continue;
                    for (auto& eid : it->second) {
                        auto* e = store.get(eid);
                        if (e && e->position && vec3_distance(*e->position, center) <= radius)
                            result.push_back(eid);
                    }
                }
        return result;
    }

    // Find entities whose bounds intersect with a ray (origin + direction * t, for t in [0, max_dist])
    // Approximate: check entities whose bounds intersect the ray's bounding cylinder
    std::vector<std::string> queryPath(const Vec3f& origin, const Vec3f& direction,
                                        float max_dist, float radius,
                                        const EntityStore& store) const {
        std::vector<std::string> result;
        Vec3f dir = vec3_normalize(direction);

        // Compute bounding box of the path
        Vec3f end = vec3_add(origin, vec3_scale(dir, max_dist));
        AABB3f path_bb;
        path_bb.expand({std::min(origin.x, end.x) - radius, std::min(origin.y, end.y) - radius, std::min(origin.z, end.z) - radius});
        path_bb.expand({std::max(origin.x, end.x) + radius, std::max(origin.y, end.y) + radius, std::max(origin.z, end.z) + radius});

        CellKey cmin = cellFor(path_bb.min);
        CellKey cmax = cellFor(path_bb.max);

        for (int cx = cmin.x; cx <= cmax.x; ++cx)
            for (int cy = cmin.y; cy <= cmax.y; ++cy)
                for (int cz = cmin.z; cz <= cmax.z; ++cz) {
                    auto it = grid.find({cx, cy, cz});
                    if (it == grid.end()) continue;
                    for (auto& eid : it->second) {
                        auto* e = store.get(eid);
                        if (!e || !e->position) continue;
                        // Point-to-ray distance
                        Vec3f to_pt = vec3_sub(*e->position, origin);
                        float t = vec3_dot(to_pt, dir);
                        if (t < 0 || t > max_dist) continue;
                        Vec3f closest = vec3_add(origin, vec3_scale(dir, t));
                        float dist = vec3_distance(*e->position, closest);
                        float eff_radius = radius;
                        if (e->bounds) {
                            auto dim = e->bounds->dimensions();
                            eff_radius += std::max({dim.x, dim.y, dim.z}) * 0.5f;
                        }
                        if (dist <= eff_radius)
                            result.push_back(eid);
                    }
                }
        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §6  DATAFLOW NODES & GRAPH
// ════════════════════════════════════════════════════════════════════════════════

struct DataflowPort {
    std::string name;
    ValueType type = ValueType::JSON_VAL;
    json schema;

    json toJson() const {
        return {{"name", name}, {"type", valueTypeName(type)}, {"schema", schema}};
    }
    static DataflowPort fromJson(const json& j) {
        return {j["name"], valueTypeFromString(j.value("type", "json")), j.value("schema", json::object())};
    }
};

enum class ProcessorType : uint8_t {
    LUA_INLINE,
    HTTP_SERVICE,
    BUILTIN,
    WEBHOOK
};

enum class TriggerType : uint8_t {
    ON_INPUT,
    PERIODIC,
    ON_DEMAND
};

struct DataflowNode {
    std::string id;
    std::string label;

    std::vector<DataflowPort> inputs;
    std::vector<DataflowPort> outputs;

    ProcessorType processor_type = ProcessorType::BUILTIN;
    std::string processor_ref;     // Lua code, URL, or builtin name
    json processor_config;

    TriggerType trigger = TriggerType::ON_INPUT;
    uint64_t interval_ms = 0;

    json toJson() const {
        json j = {{"id", id}, {"label", label}};
        j["inputs"] = json::array();
        for (auto& p : inputs) j["inputs"].push_back(p.toJson());
        j["outputs"] = json::array();
        for (auto& p : outputs) j["outputs"].push_back(p.toJson());

        const char* pt_names[] = {"lua_inline", "http_service", "builtin", "webhook"};
        j["processor_type"] = pt_names[static_cast<int>(processor_type)];
        j["processor_ref"] = processor_ref;
        if (!processor_config.is_null()) j["processor_config"] = processor_config;

        const char* tt_names[] = {"on_input", "periodic", "on_demand"};
        j["trigger"] = tt_names[static_cast<int>(trigger)];
        if (interval_ms > 0) j["interval_ms"] = interval_ms;
        return j;
    }

    static DataflowNode fromJson(const json& j) {
        DataflowNode n;
        n.id = j["id"];
        n.label = j.value("label", n.id);
        if (j.contains("inputs"))
            for (auto& p : j["inputs"]) n.inputs.push_back(DataflowPort::fromJson(p));
        if (j.contains("outputs"))
            for (auto& p : j["outputs"]) n.outputs.push_back(DataflowPort::fromJson(p));

        std::string pt = j.value("processor_type", "builtin");
        if (pt == "lua_inline")    n.processor_type = ProcessorType::LUA_INLINE;
        else if (pt == "http_service") n.processor_type = ProcessorType::HTTP_SERVICE;
        else if (pt == "webhook")  n.processor_type = ProcessorType::WEBHOOK;
        else                       n.processor_type = ProcessorType::BUILTIN;

        n.processor_ref = j.value("processor_ref", "passthrough");
        n.processor_config = j.value("processor_config", json::object());

        std::string tt = j.value("trigger", "on_input");
        if (tt == "periodic")   n.trigger = TriggerType::PERIODIC;
        else if (tt == "on_demand") n.trigger = TriggerType::ON_DEMAND;
        else                    n.trigger = TriggerType::ON_INPUT;
        n.interval_ms = j.value("interval_ms", (uint64_t)0);
        return n;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §7  DATAFLOW EDGES
// ════════════════════════════════════════════════════════════════════════════════

struct DataflowEdge {
    std::string id;
    std::string source_node_id;
    std::string source_port;
    std::string target_node_id;
    std::string target_port;

    json transform;     // field mapping: {"output.field": "input.field"}
    std::string condition;  // Lua expression filter

    json toJson() const {
        json j = {{"id", id}, {"source_node", source_node_id}, {"source_port", source_port},
                  {"target_node", target_node_id}, {"target_port", target_port}};
        if (!transform.is_null()) j["transform"] = transform;
        if (!condition.empty()) j["condition"] = condition;
        return j;
    }

    static DataflowEdge fromJson(const json& j) {
        DataflowEdge e;
        e.id = j["id"];
        e.source_node_id = j["source_node"];
        e.source_port = j["source_port"];
        e.target_node_id = j["target_node"];
        e.target_port = j["target_port"];
        e.transform = j.value("transform", json());
        e.condition = j.value("condition", "");
        return e;
    }
};

class DataflowGraph {
public:
    std::unordered_map<std::string, DataflowNode> nodes;
    std::unordered_map<std::string, DataflowEdge> edges;

    // Index: node_id → outgoing edge IDs
    std::unordered_map<std::string, std::vector<std::string>> outgoing;
    // Index: node_id → incoming edge IDs
    std::unordered_map<std::string, std::vector<std::string>> incoming;

    bool addNode(DataflowNode n) {
        if (nodes.count(n.id)) return false;
        nodes[n.id] = std::move(n);
        return true;
    }

    bool addEdge(DataflowEdge e) {
        if (edges.count(e.id)) return false;
        if (!nodes.count(e.source_node_id) || !nodes.count(e.target_node_id))
            return false;
        outgoing[e.source_node_id].push_back(e.id);
        incoming[e.target_node_id].push_back(e.id);
        edges[e.id] = std::move(e);
        return true;
    }

    // Get downstream edges from a node
    std::vector<const DataflowEdge*> getOutgoing(const std::string& node_id) const {
        std::vector<const DataflowEdge*> result;
        auto it = outgoing.find(node_id);
        if (it != outgoing.end())
            for (auto& eid : it->second) {
                auto eit = edges.find(eid);
                if (eit != edges.end()) result.push_back(&eit->second);
            }
        return result;
    }

    // Topological sort — returns node IDs in evaluation order, empty if cycle detected
    std::vector<std::string> topologicalSort() const {
        std::unordered_map<std::string, int> in_degree;
        for (auto& [nid, _] : nodes) in_degree[nid] = 0;
        for (auto& [eid, e] : edges)
            in_degree[e.target_node_id]++;

        std::queue<std::string> q;
        for (auto& [nid, deg] : in_degree)
            if (deg == 0) q.push(nid);

        std::vector<std::string> order;
        while (!q.empty()) {
            auto nid = q.front(); q.pop();
            order.push_back(nid);
            auto it = outgoing.find(nid);
            if (it != outgoing.end())
                for (auto& eid : it->second) {
                    auto eit = edges.find(eid);
                    if (eit != edges.end())
                        if (--in_degree[eit->second.target_node_id] == 0)
                            q.push(eit->second.target_node_id);
                }
        }

        return order.size() == nodes.size() ? order : std::vector<std::string>{};
    }

    json toJson() const {
        json j;
        j["nodes"] = json::object();
        for (auto& [id, n] : nodes) j["nodes"][id] = n.toJson();
        j["edges"] = json::object();
        for (auto& [id, e] : edges) j["edges"][id] = e.toJson();
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §8  SPATIAL TRIGGERS & CONTEXT PUSH
// ════════════════════════════════════════════════════════════════════════════════
// The world model actively monitors spatial relationships and pushes context
// to agents. Agents don't query — the world tells them.

enum class SpatialTriggerType : uint8_t {
    PROXIMITY,
    ENTERING_REGION,
    LEAVING_REGION,
    PATH_INTERSECTION,
    AHEAD_ON_ROUTE
};

struct SpatialTrigger {
    std::string id;
    SpatialTriggerType type;
    std::string source_schema;     // schema of the moving entity
    std::string target_schema;     // schema of what we check against
    float threshold = 50.0f;       // distance meters
    float lookahead = 10.0f;       // seconds ahead for path projection

    std::string output_channel;    // channel on source entity to push results
    std::string processor_id;      // optional dataflow node for complex processing

    std::vector<std::string> include_target_props;  // target properties to include in push

    json toJson() const {
        const char* type_names[] = {"proximity", "entering_region", "leaving_region",
                                     "path_intersection", "ahead_on_route"};
        json j = {{"id", id}, {"type", type_names[static_cast<int>(type)]},
                  {"source_schema", source_schema}, {"target_schema", target_schema},
                  {"threshold", threshold}, {"lookahead", lookahead},
                  {"output_channel", output_channel}, {"processor_id", processor_id},
                  {"include_target_props", include_target_props}};
        return j;
    }

    static SpatialTrigger fromJson(const json& j) {
        SpatialTrigger st;
        st.id = j["id"];
        std::string t = j.value("type", "proximity");
        if (t == "entering_region")     st.type = SpatialTriggerType::ENTERING_REGION;
        else if (t == "leaving_region") st.type = SpatialTriggerType::LEAVING_REGION;
        else if (t == "path_intersection") st.type = SpatialTriggerType::PATH_INTERSECTION;
        else if (t == "ahead_on_route") st.type = SpatialTriggerType::AHEAD_ON_ROUTE;
        else                            st.type = SpatialTriggerType::PROXIMITY;
        st.source_schema = j["source_schema"];
        st.target_schema = j["target_schema"];
        st.threshold = j.value("threshold", 50.0f);
        st.lookahead = j.value("lookahead", 10.0f);
        st.output_channel = j.value("output_channel", "");
        st.processor_id = j.value("processor_id", "");
        if (j.contains("include_target_props"))
            st.include_target_props = j["include_target_props"].get<std::vector<std::string>>();
        return st;
    }
};

struct ContextMatch {
    std::string target_entity_id;
    float distance;
    float time_to_contact;  // -1 if N/A
    Vec3f bearing;
    std::unordered_map<std::string, Value> target_props;
    json processor_output;  // from optional dataflow processor
};

struct ContextPush {
    std::string trigger_id;
    std::string source_entity_id;
    std::string output_channel;
    std::vector<ContextMatch> matches;
    uint64_t timestamp;

    json toJson() const {
        json j = {{"trigger", trigger_id}, {"source_entity", source_entity_id},
                  {"timestamp", timestamp}, {"matches", json::array()}};
        for (auto& m : matches) {
            json mj = {{"target_entity", m.target_entity_id},
                       {"distance", m.distance},
                       {"time_to_contact", m.time_to_contact},
                       {"bearing", {m.bearing.x, m.bearing.y, m.bearing.z}}};
            json props = json::object();
            for (auto& [k, v] : m.target_props) props[k] = v.toJson();
            mj["target_props"] = props;
            if (!m.processor_output.is_null())
                mj["processor_output"] = m.processor_output;
            j["matches"].push_back(mj);
        }
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §9  EVENT SYSTEM
// ════════════════════════════════════════════════════════════════════════════════

struct EventDef {
    std::string name;
    std::string schema_id;     // which schema can emit this
    json payload_schema;
    std::string severity;      // "info", "warning", "critical", "action"

    json toJson() const {
        return {{"name", name}, {"schema_id", schema_id},
                {"payload_schema", payload_schema}, {"severity", severity}};
    }
};

struct Event {
    std::string id;
    std::string event_def_name;
    std::string entity_id;
    Value payload;
    uint64_t timestamp;

    json toJson() const {
        return {{"id", id}, {"event", event_def_name}, {"entity_id", entity_id},
                {"payload", payload.toJson()}, {"timestamp", timestamp}};
    }
};

class EventBus {
public:
    std::unordered_map<std::string, EventDef> defs;
    std::deque<Event> history;
    size_t max_history = 10000;

    using Callback = std::function<void(const Event&)>;
    std::unordered_map<std::string, std::vector<Callback>> subscribers;

    uint64_t next_event_id = 1;

    void registerDef(EventDef def) { defs[def.name] = std::move(def); }

    void emit(const std::string& event_name, const std::string& entity_id, Value payload) {
        Event ev;
        ev.id = std::to_string(next_event_id++);
        ev.event_def_name = event_name;
        ev.entity_id = entity_id;
        ev.payload = std::move(payload);
        ev.timestamp = now_ms();

        // Notify subscribers
        auto it = subscribers.find(event_name);
        if (it != subscribers.end())
            for (auto& cb : it->second)
                cb(ev);

        // Also notify wildcard subscribers
        auto wit = subscribers.find("*");
        if (wit != subscribers.end())
            for (auto& cb : wit->second)
                cb(ev);

        history.push_back(std::move(ev));
        while (history.size() > max_history) history.pop_front();
    }

    void subscribe(const std::string& event_name, Callback cb) {
        subscribers[event_name].push_back(std::move(cb));
    }

    std::vector<const Event*> getHistory(const std::string& entity_id, uint64_t since = 0) const {
        std::vector<const Event*> result;
        for (auto& ev : history)
            if ((entity_id.empty() || ev.entity_id == entity_id) && ev.timestamp >= since)
                result.push_back(&ev);
        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §10  RELATIONS & RELATION INDEX
// ════════════════════════════════════════════════════════════════════════════════

struct Relation {
    std::string type;        // "monitors", "feeds_into", "adjacent_to", "serves"
    std::string source_id;
    std::string target_id;
    std::unordered_map<std::string, Value> properties;

    json toJson() const {
        json j = {{"type", type}, {"source", source_id}, {"target", target_id}};
        if (!properties.empty()) {
            json props = json::object();
            for (auto& [k, v] : properties) props[k] = v.toJson();
            j["properties"] = props;
        }
        return j;
    }
};

class RelationIndex {
public:
    std::vector<Relation> relations;

    // Index: entity_id → indices into relations vector (as source or target)
    std::unordered_map<std::string, std::vector<size_t>> by_entity;

    void add(Relation r) {
        size_t idx = relations.size();
        by_entity[r.source_id].push_back(idx);
        by_entity[r.target_id].push_back(idx);
        relations.push_back(std::move(r));
    }

    std::vector<const Relation*> getRelations(const std::string& entity_id,
                                                const std::string& type_filter = "") const {
        std::vector<const Relation*> result;
        auto it = by_entity.find(entity_id);
        if (it == by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relations[idx];
            if (type_filter.empty() || r.type == type_filter)
                result.push_back(&r);
        }
        return result;
    }

    // Get entities related to entity_id where entity_id is the source
    std::vector<std::string> getTargets(const std::string& source_id,
                                         const std::string& type) const {
        std::vector<std::string> result;
        auto it = by_entity.find(source_id);
        if (it == by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relations[idx];
            if (r.type == type && r.source_id == source_id)
                result.push_back(r.target_id);
        }
        return result;
    }

    // Get sources that point to target_id via a given relation type
    std::vector<std::string> getSources(const std::string& target_id,
                                         const std::string& type) const {
        std::vector<std::string> result;
        auto it = by_entity.find(target_id);
        if (it == by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relations[idx];
            if (r.type == type && r.target_id == target_id)
                result.push_back(r.source_id);
        }
        return result;
    }

    // Remove a specific relation (by source, target, type)
    bool remove(const std::string& source_id, const std::string& target_id,
                const std::string& type) {
        for (size_t i = 0; i < relations.size(); ++i) {
            auto& r = relations[i];
            if (r.source_id == source_id && r.target_id == target_id && r.type == type) {
                // Remove index entries
                auto removeIdx = [&](const std::string& eid) {
                    auto it = by_entity.find(eid);
                    if (it != by_entity.end()) {
                        auto& vec = it->second;
                        vec.erase(std::remove(vec.begin(), vec.end(), i), vec.end());
                    }
                };
                removeIdx(source_id);
                removeIdx(target_id);

                // Swap-remove: move last element into this slot
                if (i < relations.size() - 1) {
                    auto& last = relations.back();
                    std::string last_src = last.source_id;
                    std::string last_tgt = last.target_id;
                    size_t last_idx = relations.size() - 1;

                    // Update index references from last_idx to i
                    auto reindex = [&](const std::string& eid) {
                        auto it = by_entity.find(eid);
                        if (it != by_entity.end())
                            for (auto& idx : it->second)
                                if (idx == last_idx) { idx = i; break; }
                    };
                    reindex(last_src);
                    reindex(last_tgt);

                    relations[i] = std::move(relations.back());
                }
                relations.pop_back();
                return true;
            }
        }
        return false;
    }

    // Remove all relations involving an entity
    void removeByEntity(const std::string& entity_id) {
        // Collect all relations to remove (iterate backwards for safe removal)
        std::vector<size_t> to_remove;
        auto it = by_entity.find(entity_id);
        if (it != by_entity.end())
            to_remove = it->second;

        // Sort descending so removal doesn't shift indices
        std::sort(to_remove.begin(), to_remove.end(), std::greater<size_t>());
        for (auto idx : to_remove) {
            if (idx >= relations.size()) continue;
            auto& r = relations[idx];
            remove(r.source_id, r.target_id, r.type);
        }
    }

    json toJson() const {
        json j = json::array();
        for (auto& r : relations) j.push_back(r.toJson());
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §11  RULES (LUA REACTIVE LOGIC)
// ════════════════════════════════════════════════════════════════════════════════

struct Rule {
    std::string id;
    std::string trigger_property;  // property to watch, or "*" for any
    std::string condition;          // Lua expression
    std::string script;             // Lua code block

    json toJson() const {
        return {{"id", id}, {"trigger", trigger_property},
                {"condition", condition}, {"script", script}};
    }

    static Rule fromJson(const json& j) {
        Rule r;
        r.id = j["id"];
        r.trigger_property = j.value("trigger", "*");
        r.condition = j.value("condition", "");
        r.script = j.value("script", "");
        return r;
    }
};

// Deferred: Schema::toJson/fromJson (depends on Rule)
json Schema::toJson() const {
    json j = {{"id", id}, {"label", label}, {"traits", traits},
              {"allowed_children", allowed_children}};
    j["properties"] = json::array();
    for (auto& p : properties) j["properties"].push_back(p.toJson());
    j["channels"] = json::array();
    for (auto& c : channels) j["channels"].push_back(c.toJson());
    j["rules"] = json::array();
    for (auto& r : rules) j["rules"].push_back(r.toJson());
    if (!access_policy_json.is_null()) j["access_policy"] = access_policy_json;
    return j;
}

Schema Schema::fromJson(const json& j) {
    Schema s;
    s.id = j["id"];
    s.label = j.value("label", s.id);
    if (j.contains("properties"))
        for (auto& p : j["properties"]) s.properties.push_back(PropertyDef::fromJson(p));
    if (j.contains("traits")) s.traits = j["traits"].get<std::vector<std::string>>();
    if (j.contains("allowed_children")) s.allowed_children = j["allowed_children"].get<std::vector<std::string>>();
    if (j.contains("channels"))
        for (auto& c : j["channels"]) s.channels.push_back(ChannelDef::fromJson(c));
    if (j.contains("rules"))
        for (auto& r : j["rules"]) s.rules.push_back(Rule::fromJson(r));
    if (j.contains("access_policy")) s.access_policy_json = j["access_policy"];
    return s;
}

// ════════════════════════════════════════════════════════════════════════════════
// §12  MUTATION LOG
// ════════════════════════════════════════════════════════════════════════════════

enum class MutationType : uint8_t {
    SET_PROPERTY,
    SET_POSITION,
    SET_VELOCITY,
    SET_BOUNDS,
    ADD_CHILD,
    REMOVE_CHILD,
    PUSH_CHANNEL,
    PUSH_OUTPUT,
    EMIT_EVENT
};

struct Mutation {
    MutationType type;
    std::string entity_id;
    std::string key;           // property name, channel name, or event name
    Value value;
    uint64_t timestamp = 0;
    uint64_t sequence = 0;

    json toJson() const {
        const char* names[] = {"set_property", "set_position", "set_velocity", "set_bounds",
                                "add_child", "remove_child", "push_channel", "push_output", "emit_event"};
        return {{"type", names[static_cast<int>(type)]}, {"entity_id", entity_id},
                {"key", key}, {"value", value.toJson()},
                {"timestamp", timestamp}, {"sequence", sequence}};
    }
};

class MutationLog {
public:
    std::deque<Mutation> log;
    size_t max_size = 50000;
    uint64_t next_seq = 1;

    void record(Mutation m) {
        m.timestamp = now_ms();
        m.sequence = next_seq++;
        log.push_back(std::move(m));
        while (log.size() > max_size) log.pop_front();
    }

    std::vector<const Mutation*> since(uint64_t seq) const {
        std::vector<const Mutation*> result;
        for (auto& m : log)
            if (m.sequence >= seq) result.push_back(&m);
        return result;
    }

    std::vector<const Mutation*> forEntity(const std::string& entity_id, size_t limit = 100) const {
        std::vector<const Mutation*> result;
        for (auto it = log.rbegin(); it != log.rend() && result.size() < limit; ++it)
            if (it->entity_id == entity_id) result.push_back(&*it);
        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §13  BUILT-IN PROCESSORS
// ════════════════════════════════════════════════════════════════════════════════

using ProcessorFn = std::function<json(const json& input, const json& config,
                                        const Entity& entity, const EntityStore& store)>;

std::unordered_map<std::string, ProcessorFn>& builtinProcessors() {
    static std::unordered_map<std::string, ProcessorFn> processors;
    static bool initialized = false;

    if (!initialized) {
        initialized = true;

        // passthrough — just returns the input as-is
        processors["passthrough"] = [](const json& input, const json&,
                                        const Entity&, const EntityStore&) -> json {
            return input;
        };

        // accumulator — maintains running sum and count
        processors["accumulator"] = [](const json& input, const json& config,
                                        const Entity& entity, const EntityStore&) -> json {
            std::string field = config.value("field", "value");
            double val = input.value(field, 0.0);

            // Read current accumulators from entity properties
            double sum = entity.getProperty("_acc_sum").asNumber() + val;
            double count = entity.getProperty("_acc_count").asNumber() + 1;

            return {{"sum", sum}, {"count", count}, {"average", sum / count},
                    {"latest", val},
                    {"_mutations", {
                        {{"type", "set_property"}, {"key", "_acc_sum"}, {"value", sum}},
                        {{"type", "set_property"}, {"key", "_acc_count"}, {"value", count}}
                    }}};
        };

        // threshold — compare value against threshold, emit alert
        processors["threshold"] = [](const json& input, const json& config,
                                      const Entity&, const EntityStore&) -> json {
            std::string field = config.value("field", "value");
            double val = input.value(field, 0.0);
            double thresh = config.value("threshold", 0.0);
            std::string op = config.value("operator", ">");
            bool alert = false;

            if (op == ">" && val > thresh) alert = true;
            else if (op == "<" && val < thresh) alert = true;
            else if (op == ">=" && val >= thresh) alert = true;
            else if (op == "<=" && val <= thresh) alert = true;
            else if (op == "==" && std::abs(val - thresh) < 1e-9) alert = true;

            return {{"value", val}, {"threshold", thresh}, {"alert", alert},
                    {"severity", alert ? config.value("severity", "warning") : "ok"}};
        };

        // spatial_distance — compute distance between two positions
        processors["spatial_distance"] = [](const json& input, const json&,
                                             const Entity&, const EntityStore& store) -> json {
            if (!input.contains("entity_a") || !input.contains("entity_b"))
                return {{"error", "need entity_a and entity_b"}};

            auto* a = store.get(input["entity_a"].get<std::string>());
            auto* b = store.get(input["entity_b"].get<std::string>());
            if (!a || !b || !a->position || !b->position)
                return {{"error", "entities not spatial"}};

            float dist = vec3_distance(*a->position, *b->position);
            Vec3f bearing = vec3_normalize(vec3_sub(*b->position, *a->position));

            return {{"distance", dist}, {"bearing", {bearing.x, bearing.y, bearing.z}},
                    {"warning", dist < 10.0f}};
        };

        // append_history — appends to a JSON array property
        processors["append_history"] = [](const json& input, const json& config,
                                           const Entity& entity, const EntityStore&) -> json {
            std::string prop = config.value("property", "history");
            size_t max_size = config.value("max_size", (size_t)1000);

            json history = entity.getProperty(prop).json_val;
            if (!history.is_array()) history = json::array();
            history.push_back(input);
            while (history.size() > max_size)
                history.erase(history.begin());

            return {{"history", history}, {"size", history.size()},
                    {"_mutations", {{{"type", "set_property"}, {"key", prop}, {"value", history}}}}};
        };

        // flow_solver — max-flow on a relation subgraph
        // Input: {source, sink, relation_type, capacity_field}
        // Uses Ford-Fulkerson with BFS (Edmonds-Karp)
        processors["flow_solver"] = [](const json& input, const json&,
                                        const Entity&, const EntityStore& store) -> json {
            std::string source = input.value("source", "");
            std::string sink = input.value("sink", "");
            std::string rel_type = input.value("relation_type", "");
            std::string cap_field = input.value("capacity_field", "capacity");

            if (source.empty() || sink.empty() || rel_type.empty())
                return {{"error", "need source, sink, relation_type"}};

            // Build adjacency with capacities (simplified: returns graph structure)
            // Full max-flow is delegated to external solver via HTTP_SERVICE in production.
            // This builtin returns the graph data formatted for a solver.
            json graph = {{"source", source}, {"sink", sink}, {"edges", json::array()}};
            // Note: would need RelationIndex passed in — this is a stub that returns the request
            return {{"_pending_solver", true}, {"graph_request", graph},
                    {"message", "Use HTTP_SERVICE processor with an external solver for production max-flow"}};
        };

        // route_optimizer — Dijkstra-based routing
        // Input: {origin, destinations: [...], relation_type, weight_field}
        // Uses nearest-neighbor heuristic for multi-stop
        processors["route_optimizer"] = [](const json& input, const json&,
                                            const Entity&, const EntityStore& store) -> json {
            std::string origin = input.value("origin", "");
            std::string rel_type = input.value("relation_type", "");
            std::string weight_field = input.value("weight_field", "distance");

            if (origin.empty() || rel_type.empty())
                return {{"error", "need origin, relation_type"}};

            if (!input.contains("destinations") || !input["destinations"].is_array())
                return {{"error", "need destinations array"}};

            auto destinations = input["destinations"].get<std::vector<std::string>>();

            // Nearest-neighbor heuristic using spatial distance
            std::vector<std::string> route = {origin};
            std::unordered_set<std::string> remaining(destinations.begin(), destinations.end());
            std::string current = origin;
            double total_cost = 0;

            while (!remaining.empty()) {
                double best_dist = std::numeric_limits<double>::max();
                std::string best;
                for (auto& dest : remaining) {
                    auto* ce = store.get(current);
                    auto* de = store.get(dest);
                    if (ce && de && ce->position && de->position) {
                        double d = vec3_distance(*ce->position, *de->position);
                        if (d < best_dist) { best_dist = d; best = dest; }
                    }
                }
                if (best.empty()) break;
                route.push_back(best);
                total_cost += best_dist;
                current = best;
                remaining.erase(best);
            }

            return {{"route", route}, {"total_cost", total_cost},
                    {"stops", route.size()}, {"unrouted", remaining.size()}};
        };
    }

    return processors;
}

// ════════════════════════════════════════════════════════════════════════════════
// §14  LUA ENGINE (OPTIONAL)
// ════════════════════════════════════════════════════════════════════════════════

class LuaEngine {
#ifdef HAS_LUA
    lua_State* L = nullptr;
#endif
    bool available = false;

public:
    // A cross-entity mutation request from Lua
    struct CrossEntityMutation {
        std::string entity_id;
        std::string key;
        Value value;
        bool ephemeral = false;
        uint64_t ttl_ms = 0;
    };

    // A push-output request from Lua
    struct OutputPush {
        std::string entity_id;
        std::string channel;
        Value value;
    };

    struct LuaResult {
        bool success = false;
        std::string error;
        std::vector<Mutation> mutations;                    // self-mutations (backward compat)
        std::vector<CrossEntityMutation> cross_mutations;   // cross-entity mutations
        std::vector<OutputPush> output_pushes;              // cross-entity output channel pushes
        std::vector<std::pair<std::string, Value>> events;  // event_name, payload
    };

    LuaEngine() {
#ifdef HAS_LUA
        L = luaL_newstate();
        if (L) {
            luaL_openlibs(L);
            available = true;
        }
#endif
    }

    ~LuaEngine() {
#ifdef HAS_LUA
        if (L) lua_close(L);
#endif
    }

    bool isAvailable() const { return available; }

    // Evaluate a condition expression. Returns true if condition passes.
    bool evaluateCondition(const std::string& expr, const Entity& entity) {
        if (!available || expr.empty()) return true;
#ifdef HAS_LUA
        // Build Lua environment with entity properties
        std::string setup = "entity = { props = {} }\n";
        for (auto& [k, v] : entity.properties) {
            if (v.type == ValueType::NUMBER)
                setup += "entity.props." + k + " = " + std::to_string(v.num_val) + "\n";
            else if (v.type == ValueType::BOOL)
                setup += "entity.props." + k + " = " + (v.bool_val ? "true" : "false") + "\n";
            else if (v.type == ValueType::STRING)
                setup += "entity.props." + k + " = \"" + v.str_val + "\"\n";
        }
        setup += "return " + expr;

        if (luaL_dostring(L, setup.c_str()) == LUA_OK) {
            bool result = lua_toboolean(L, -1);
            lua_pop(L, 1);
            return result;
        }
        lua_pop(L, 1);
#endif
        return true;
    }

    // Execute a rule script. Returns mutations, cross-entity mutations, output pushes, and events.
    // The Lua sandbox provides:
    //   set_property(entity_id, key, value)                  -- cross-entity permanent mutation
    //   set_property_ephemeral(entity_id, key, value, ttl)   -- cross-entity ephemeral mutation
    //   push_output(entity_id, channel, value)               -- push to another entity's output
    //   emit_event(name, payload)                            -- emit an event
    //   get_property(entity_id, key)                         -- read another entity (via entity_store ref)
    //   entity.id, entity.props.*                            -- current entity context
    LuaResult executeRule(const std::string& script, const Entity& entity,
                           const EntityStore* store = nullptr) {
        LuaResult result;
        if (!available || script.empty()) {
            result.success = true;
            return result;
        }
#ifdef HAS_LUA
        // Stash pointers for Lua callbacks
        lua_pushlightuserdata(L, &result);
        lua_setglobal(L, "_result_ptr");
        lua_pushlightuserdata(L, const_cast<EntityStore*>(store));
        lua_setglobal(L, "_store_ptr");

        // Register C functions
        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_result_ptr");
            auto* res = static_cast<LuaResult*>(lua_touserdata(LS, -1));
            lua_pop(LS, 1);
            CrossEntityMutation cm;
            cm.entity_id = luaL_checkstring(LS, 1);
            cm.key = luaL_checkstring(LS, 2);
            if (lua_isnumber(LS, 3))
                cm.value = Value::number(lua_tonumber(LS, 3));
            else if (lua_isboolean(LS, 3))
                cm.value = Value::boolean(lua_toboolean(LS, 3));
            else if (lua_isstring(LS, 3))
                cm.value = Value::string(lua_tostring(LS, 3));
            cm.ephemeral = false;
            res->cross_mutations.push_back(cm);
            return 0;
        });
        lua_setglobal(L, "set_property");

        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_result_ptr");
            auto* res = static_cast<LuaResult*>(lua_touserdata(LS, -1));
            lua_pop(LS, 1);
            CrossEntityMutation cm;
            cm.entity_id = luaL_checkstring(LS, 1);
            cm.key = luaL_checkstring(LS, 2);
            if (lua_isnumber(LS, 3))
                cm.value = Value::number(lua_tonumber(LS, 3));
            else if (lua_isboolean(LS, 3))
                cm.value = Value::boolean(lua_toboolean(LS, 3));
            else if (lua_isstring(LS, 3))
                cm.value = Value::string(lua_tostring(LS, 3));
            cm.ephemeral = true;
            cm.ttl_ms = static_cast<uint64_t>(luaL_checknumber(LS, 4));
            res->cross_mutations.push_back(cm);
            return 0;
        });
        lua_setglobal(L, "set_property_ephemeral");

        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_result_ptr");
            auto* res = static_cast<LuaResult*>(lua_touserdata(LS, -1));
            lua_pop(LS, 1);
            OutputPush op;
            op.entity_id = luaL_checkstring(LS, 1);
            op.channel = luaL_checkstring(LS, 2);
            if (lua_isnumber(LS, 3))
                op.value = Value::number(lua_tonumber(LS, 3));
            else if (lua_isboolean(LS, 3))
                op.value = Value::boolean(lua_toboolean(LS, 3));
            else if (lua_isstring(LS, 3))
                op.value = Value::string(lua_tostring(LS, 3));
            res->output_pushes.push_back(op);
            return 0;
        });
        lua_setglobal(L, "push_output");

        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_result_ptr");
            auto* res = static_cast<LuaResult*>(lua_touserdata(LS, -1));
            lua_pop(LS, 1);
            std::string name = luaL_checkstring(LS, 1);
            Value payload;
            if (lua_isnumber(LS, 2))
                payload = Value::number(lua_tonumber(LS, 2));
            else if (lua_isboolean(LS, 2))
                payload = Value::boolean(lua_toboolean(LS, 2));
            else if (lua_isstring(LS, 2))
                payload = Value::string(lua_tostring(LS, 2));
            res->events.push_back({name, payload});
            return 0;
        });
        lua_setglobal(L, "emit_event");

        // get_property(entity_id, key) — read another entity's property
        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_store_ptr");
            auto* st = static_cast<EntityStore*>(lua_touserdata(LS, -1));
            lua_pop(LS, 1);
            if (!st) { lua_pushnil(LS); return 1; }
            std::string eid = luaL_checkstring(LS, 1);
            std::string key = luaL_checkstring(LS, 2);
            auto* e = st->get(eid);
            if (!e) { lua_pushnil(LS); return 1; }
            auto val = e->getProperty(key);
            switch (val.type) {
                case ValueType::NUMBER: lua_pushnumber(LS, val.num_val); break;
                case ValueType::BOOL:   lua_pushboolean(LS, val.bool_val); break;
                case ValueType::STRING: lua_pushstring(LS, val.str_val.c_str()); break;
                default: lua_pushnil(LS); break;
            }
            return 1;
        });
        lua_setglobal(L, "get_property");

        // Set up entity context
        std::string setup = "entity = { id = \"" + entity.id + "\", schema = \"" + entity.schema_id + "\", props = {} }\n";
        for (auto& [k, v] : entity.properties) {
            if (v.type == ValueType::NUMBER)
                setup += "entity.props." + k + " = " + std::to_string(v.num_val) + "\n";
            else if (v.type == ValueType::BOOL)
                setup += "entity.props." + k + " = " + (v.bool_val ? "true" : "false") + "\n";
            else if (v.type == ValueType::STRING)
                setup += "entity.props." + k + " = \"" + v.str_val + "\"\n";
        }

        std::string full_script = setup + script;

        if (luaL_dostring(L, full_script.c_str()) == LUA_OK) {
            result.success = true;
            lua_settop(L, 0);
        } else {
            result.error = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
#else
        result.success = true;  // no-op when Lua unavailable
#endif
        return result;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §16  ACCESS POLICY — PER-SCHEMA PERMISSION DECLARATIONS
// ════════════════════════════════════════════════════════════════════════════════
// Every schema declares what it exposes and what it accepts, at what permission level.
// Properties and channels each have independent read/write access requirements.

enum class AccessLevel : uint8_t {
    NONE     = 0,   // no access at all
    METADATA = 1,   // id, schema_id, parent_id, position (coarse)
    SUMMARY  = 2,   // + selected "public" properties
    DETAILED = 3,   // + all properties, channel last-values
    FULL     = 4,   // + channel history, mutation log, internal state
    ADMIN    = 5    // + can modify schema, delete entity
};

const char* accessLevelName(AccessLevel l) {
    switch (l) {
        case AccessLevel::NONE:     return "none";
        case AccessLevel::METADATA: return "metadata";
        case AccessLevel::SUMMARY:  return "summary";
        case AccessLevel::DETAILED: return "detailed";
        case AccessLevel::FULL:     return "full";
        case AccessLevel::ADMIN:    return "admin";
    }
    return "none";
}

AccessLevel accessLevelFromString(const std::string& s) {
    if (s == "metadata") return AccessLevel::METADATA;
    if (s == "summary")  return AccessLevel::SUMMARY;
    if (s == "detailed") return AccessLevel::DETAILED;
    if (s == "full")     return AccessLevel::FULL;
    if (s == "admin")    return AccessLevel::ADMIN;
    return AccessLevel::NONE;
}

enum class MutateScope : uint8_t {
    DENY        = 0,
    EPHEMERAL   = 1,   // can only make time-bounded mutations (auto-revert)
    PERSISTENT  = 2,   // can make permanent changes
    STRUCTURAL  = 3    // can add/remove children, channels, modify schema
};

const char* mutateScopeName(MutateScope s) {
    switch (s) {
        case MutateScope::DENY:       return "deny";
        case MutateScope::EPHEMERAL:  return "ephemeral";
        case MutateScope::PERSISTENT: return "persistent";
        case MutateScope::STRUCTURAL: return "structural";
    }
    return "deny";
}

MutateScope mutateScopeFromString(const std::string& s) {
    if (s == "ephemeral")  return MutateScope::EPHEMERAL;
    if (s == "persistent") return MutateScope::PERSISTENT;
    if (s == "structural") return MutateScope::STRUCTURAL;
    return MutateScope::DENY;
}

struct PropertyAccess {
    std::string property_name;     // specific property, or "*" for fallback
    AccessLevel min_read = AccessLevel::DETAILED;
    MutateScope min_write = MutateScope::PERSISTENT;

    json toJson() const {
        return {{"property", property_name},
                {"min_read", accessLevelName(min_read)},
                {"min_write", mutateScopeName(min_write)}};
    }

    static PropertyAccess fromJson(const json& j) {
        PropertyAccess pa;
        pa.property_name = j.value("property", "*");
        pa.min_read = accessLevelFromString(j.value("min_read", "detailed"));
        pa.min_write = mutateScopeFromString(j.value("min_write", "persistent"));
        return pa;
    }
};

struct ChannelAccess {
    std::string channel_name;
    AccessLevel min_push = AccessLevel::DETAILED;   // minimum level to push data in
    AccessLevel min_read = AccessLevel::SUMMARY;     // minimum level to read channel data

    json toJson() const {
        return {{"channel", channel_name},
                {"min_push", accessLevelName(min_push)},
                {"min_read", accessLevelName(min_read)}};
    }

    static ChannelAccess fromJson(const json& j) {
        ChannelAccess ca;
        ca.channel_name = j.value("channel", "*");
        ca.min_push = accessLevelFromString(j.value("min_push", "detailed"));
        ca.min_read = accessLevelFromString(j.value("min_read", "summary"));
        return ca;
    }
};

struct AccessPolicy {
    std::vector<PropertyAccess> property_access;
    std::vector<ChannelAccess> channel_access;

    // Defaults when property/channel not explicitly listed
    AccessLevel default_read = AccessLevel::DETAILED;
    MutateScope default_write = MutateScope::PERSISTENT;
    AccessLevel default_channel_push = AccessLevel::DETAILED;
    AccessLevel default_channel_read = AccessLevel::SUMMARY;

    // Resolve read requirement for a specific property
    AccessLevel readLevelFor(const std::string& prop) const {
        for (auto& pa : property_access)
            if (pa.property_name == prop || pa.property_name == "*")
                return pa.min_read;
        return default_read;
    }

    // Resolve write requirement for a specific property
    MutateScope writeScopeFor(const std::string& prop) const {
        for (auto& pa : property_access)
            if (pa.property_name == prop || pa.property_name == "*")
                return pa.min_write;
        return default_write;
    }

    // Resolve push requirement for a specific channel
    AccessLevel pushLevelFor(const std::string& chan) const {
        for (auto& ca : channel_access)
            if (ca.channel_name == chan || ca.channel_name == "*")
                return ca.min_push;
        return default_channel_push;
    }

    // Resolve read requirement for a specific channel
    AccessLevel channelReadLevelFor(const std::string& chan) const {
        for (auto& ca : channel_access)
            if (ca.channel_name == chan || ca.channel_name == "*")
                return ca.min_read;
        return default_channel_read;
    }

    json toJson() const {
        json j;
        j["property_access"] = json::array();
        for (auto& pa : property_access) j["property_access"].push_back(pa.toJson());
        j["channel_access"] = json::array();
        for (auto& ca : channel_access) j["channel_access"].push_back(ca.toJson());
        j["default_read"] = accessLevelName(default_read);
        j["default_write"] = mutateScopeName(default_write);
        j["default_channel_push"] = accessLevelName(default_channel_push);
        j["default_channel_read"] = accessLevelName(default_channel_read);
        return j;
    }

    static AccessPolicy fromJson(const json& j) {
        AccessPolicy ap;
        if (j.contains("property_access"))
            for (auto& pa : j["property_access"])
                ap.property_access.push_back(PropertyAccess::fromJson(pa));
        if (j.contains("channel_access"))
            for (auto& ca : j["channel_access"])
                ap.channel_access.push_back(ChannelAccess::fromJson(ca));
        ap.default_read = accessLevelFromString(j.value("default_read", "detailed"));
        ap.default_write = mutateScopeFromString(j.value("default_write", "persistent"));
        ap.default_channel_push = accessLevelFromString(j.value("default_channel_push", "detailed"));
        ap.default_channel_read = accessLevelFromString(j.value("default_channel_read", "summary"));
        return ap;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §17  PRINCIPALS & GRANTS
// ════════════════════════════════════════════════════════════════════════════════
// A principal is an identity (user, API key, entity, service) with grants
// that define what it can read/write on which entities or schemas.

struct Principal {
    std::string id;
    std::string label;

    enum class TargetType : uint8_t { ENTITY, SCHEMA, GLOBAL };

    struct Grant {
        std::string target;         // entity_id, schema_id, or "*"
        TargetType target_type = TargetType::GLOBAL;
        AccessLevel read_level = AccessLevel::NONE;
        MutateScope write_scope = MutateScope::DENY;
        uint64_t expires_at = 0;    // 0 = never expires

        bool isExpired() const {
            return expires_at > 0 && now_ms() > expires_at;
        }

        json toJson() const {
            const char* tt[] = {"entity", "schema", "global"};
            return {{"target", target},
                    {"target_type", tt[static_cast<int>(target_type)]},
                    {"read_level", accessLevelName(read_level)},
                    {"write_scope", mutateScopeName(write_scope)},
                    {"expires_at", expires_at}};
        }

        static Grant fromJson(const json& j) {
            Grant g;
            g.target = j.value("target", "*");
            std::string tt = j.value("target_type", "global");
            if (tt == "entity")      g.target_type = TargetType::ENTITY;
            else if (tt == "schema") g.target_type = TargetType::SCHEMA;
            else                     g.target_type = TargetType::GLOBAL;
            g.read_level = accessLevelFromString(j.value("read_level", "none"));
            g.write_scope = mutateScopeFromString(j.value("write_scope", "deny"));
            g.expires_at = j.value("expires_at", (uint64_t)0);
            return g;
        }
    };

    std::vector<Grant> grants;

    // Resolve the best access level this principal has for a given entity
    AccessLevel resolveReadLevel(const std::string& entity_id,
                                  const std::string& schema_id) const {
        AccessLevel best = AccessLevel::NONE;
        for (auto& g : grants) {
            if (g.isExpired()) continue;
            bool matches = false;
            switch (g.target_type) {
                case TargetType::GLOBAL:
                    matches = (g.target == "*");
                    break;
                case TargetType::ENTITY:
                    matches = (g.target == entity_id);
                    break;
                case TargetType::SCHEMA:
                    matches = (g.target == schema_id);
                    break;
            }
            if (matches && static_cast<uint8_t>(g.read_level) > static_cast<uint8_t>(best))
                best = g.read_level;
        }
        return best;
    }

    // Resolve the best write scope this principal has for a given entity
    MutateScope resolveWriteScope(const std::string& entity_id,
                                    const std::string& schema_id) const {
        MutateScope best = MutateScope::DENY;
        for (auto& g : grants) {
            if (g.isExpired()) continue;
            bool matches = false;
            switch (g.target_type) {
                case TargetType::GLOBAL:
                    matches = (g.target == "*");
                    break;
                case TargetType::ENTITY:
                    matches = (g.target == entity_id);
                    break;
                case TargetType::SCHEMA:
                    matches = (g.target == schema_id);
                    break;
            }
            if (matches && static_cast<uint8_t>(g.write_scope) > static_cast<uint8_t>(best))
                best = g.write_scope;
        }
        return best;
    }

    json toJson() const {
        json j = {{"id", id}, {"label", label}};
        j["grants"] = json::array();
        for (auto& g : grants) j["grants"].push_back(g.toJson());
        return j;
    }

    static Principal fromJson(const json& j) {
        Principal p;
        p.id = j["id"];
        p.label = j.value("label", "");
        if (j.contains("grants"))
            for (auto& gj : j["grants"])
                p.grants.push_back(Grant::fromJson(gj));
        return p;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §18  EPHEMERAL MUTATIONS — TIME-BOUNDED STATE CHANGES
// ════════════════════════════════════════════════════════════════════════════════
// Mutations that auto-revert after a TTL. A sensor can temporarily flip a light
// to "on" but the light reverts to its prior state after the TTL expires.

struct EphemeralMutation {
    std::string id;
    Mutation mutation;
    Value original_value;      // what to revert to when TTL expires
    uint64_t applied_at = 0;
    uint64_t expires_at = 0;   // auto-revert time (epoch ms)
    std::string principal_id;  // who applied it
    bool reverted = false;

    json toJson() const {
        return {{"id", id}, {"mutation", mutation.toJson()},
                {"original_value", original_value.toJson()},
                {"applied_at", applied_at}, {"expires_at", expires_at},
                {"principal_id", principal_id}, {"reverted", reverted}};
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §20  INTENTS — SUPPLY / DEMAND DECLARATIONS
// ════════════════════════════════════════════════════════════════════════════════
// An entity declares what it needs or offers. The world model matches compatible
// intents and forms contracts automatically.

struct Intent {
    std::string id;
    std::string entity_id;          // who has this intent
    std::string resource_type;      // "painting_service", "taxi_ride", "electricity_kwh"

    enum Direction : uint8_t { OFFER = 0, NEED = 1 } direction = NEED;

    json provisions;                // what is offered (OFFER intents)
    json requirements;              // what is needed (NEED intents)
    float quantity = 1.0f;          // units available/needed
    std::string status;             // "active", "matched", "fulfilled", "expired", "cancelled"
    uint64_t created_at = 0;
    uint64_t expires_at = 0;        // 0 = no expiry
    int priority = 0;               // higher = more urgent

    bool isActive() const { return status == "active"; }
    bool isExpired() const { return expires_at > 0 && now_ms() > expires_at; }

    json toJson() const {
        return {{"id", id}, {"entity_id", entity_id}, {"resource_type", resource_type},
                {"direction", direction == OFFER ? "offer" : "need"},
                {"provisions", provisions}, {"requirements", requirements},
                {"quantity", quantity}, {"status", status},
                {"created_at", created_at}, {"expires_at", expires_at},
                {"priority", priority}};
    }

    static Intent fromJson(const json& j) {
        Intent i;
        i.id = j["id"];
        i.entity_id = j["entity_id"];
        i.resource_type = j["resource_type"];
        i.direction = (j.value("direction", "need") == "offer") ? OFFER : NEED;
        i.provisions = j.value("provisions", json::object());
        i.requirements = j.value("requirements", json::object());
        i.quantity = j.value("quantity", 1.0f);
        i.status = j.value("status", "active");
        i.created_at = j.value("created_at", (uint64_t)0);
        i.expires_at = j.value("expires_at", (uint64_t)0);
        i.priority = j.value("priority", 0);
        return i;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §21  MATCH RULES — WHAT MAKES TWO INTENTS COMPATIBLE
// ════════════════════════════════════════════════════════════════════════════════
// Without a MatchRule, the world model doesn't know that a painter's rate:45
// satisfies a homeowner's max_rate:60. MatchRules define the comparison logic.

struct FieldComparison {
    std::string offer_field;    // field in offer.provisions
    std::string need_field;     // field in need.requirements
    std::string op;             // "==", "<=", ">=", "<", ">", "contains", "in"

    bool evaluate(const json& offer_provisions, const json& need_requirements) const {
        if (!offer_provisions.contains(offer_field) || !need_requirements.contains(need_field))
            return false;

        auto& ov = offer_provisions[offer_field];
        auto& nv = need_requirements[need_field];

        if (op == "==") return ov == nv;
        if (op == "!=") return ov != nv;

        // Numeric comparisons
        if (ov.is_number() && nv.is_number()) {
            double od = ov.get<double>(), nd = nv.get<double>();
            if (op == "<=") return od <= nd;
            if (op == ">=") return od >= nd;
            if (op == "<")  return od < nd;
            if (op == ">")  return od > nd;
        }

        // String contains
        if (op == "contains" && ov.is_string() && nv.is_string())
            return ov.get<std::string>().find(nv.get<std::string>()) != std::string::npos;

        // Array "in" check
        if (op == "in" && nv.is_array()) {
            for (auto& item : nv)
                if (item == ov) return true;
            return false;
        }

        return false;
    }

    json toJson() const {
        return {{"offer_field", offer_field}, {"need_field", need_field}, {"op", op}};
    }

    static FieldComparison fromJson(const json& j) {
        return {j["offer_field"], j["need_field"], j.value("op", "==")};
    }
};

struct MatchRule {
    std::string id;
    std::string resource_type;      // which resource type this rule governs
    std::vector<FieldComparison> field_comparisons;  // ALL must pass for a match
    std::string lua_scorer;         // optional Lua that returns a numeric score
    bool auto_contract = true;      // automatically form contract on match
    std::string workflow_def_id;    // optional: start this workflow on contract
    bool spatial_preference = false;// prefer closer matches
    float max_distance = 0.0f;     // 0 = no distance limit

    json toJson() const {
        json j = {{"id", id}, {"resource_type", resource_type},
                  {"auto_contract", auto_contract},
                  {"workflow_def_id", workflow_def_id},
                  {"spatial_preference", spatial_preference},
                  {"max_distance", max_distance}};
        j["field_comparisons"] = json::array();
        for (auto& fc : field_comparisons) j["field_comparisons"].push_back(fc.toJson());
        if (!lua_scorer.empty()) j["lua_scorer"] = lua_scorer;
        return j;
    }

    static MatchRule fromJson(const json& j) {
        MatchRule mr;
        mr.id = j["id"];
        mr.resource_type = j["resource_type"];
        if (j.contains("field_comparisons"))
            for (auto& fc : j["field_comparisons"])
                mr.field_comparisons.push_back(FieldComparison::fromJson(fc));
        mr.lua_scorer = j.value("lua_scorer", "");
        mr.auto_contract = j.value("auto_contract", true);
        mr.workflow_def_id = j.value("workflow_def_id", "");
        mr.spatial_preference = j.value("spatial_preference", false);
        mr.max_distance = j.value("max_distance", 0.0f);
        return mr;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §22  CONTRACTS — BINDING AGREEMENTS BETWEEN ENTITIES
// ════════════════════════════════════════════════════════════════════════════════
// Created when a match is found. Binds parties with terms, tracks lifecycle.
// Relations of type "bound_by" connect parties to the contract.

struct Contract {
    std::string id;
    std::vector<std::string> party_ids;     // entity IDs of all parties
    std::vector<std::string> intent_ids;    // intents that formed this contract
    std::string resource_type;
    json terms;                             // merged provisions + requirements
    std::string status;                     // "pending", "active", "fulfilled", "breached", "expired"
    std::string workflow_instance_id;       // optional governing workflow
    uint64_t created_at = 0;
    uint64_t expires_at = 0;                // 0 = no expiry
    json obligations;                       // per-party obligations

    bool isExpired() const { return expires_at > 0 && now_ms() > expires_at; }

    json toJson() const {
        return {{"id", id}, {"party_ids", party_ids}, {"intent_ids", intent_ids},
                {"resource_type", resource_type}, {"terms", terms},
                {"status", status}, {"workflow_instance_id", workflow_instance_id},
                {"created_at", created_at}, {"expires_at", expires_at},
                {"obligations", obligations}};
    }

    static Contract fromJson(const json& j) {
        Contract c;
        c.id = j["id"];
        c.party_ids = j.value("party_ids", std::vector<std::string>{});
        c.intent_ids = j.value("intent_ids", std::vector<std::string>{});
        c.resource_type = j.value("resource_type", "");
        c.terms = j.value("terms", json::object());
        c.status = j.value("status", "pending");
        c.workflow_instance_id = j.value("workflow_instance_id", "");
        c.created_at = j.value("created_at", (uint64_t)0);
        c.expires_at = j.value("expires_at", (uint64_t)0);
        c.obligations = j.value("obligations", json::object());
        return c;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §23  WORKFLOWS — STATE MACHINE DEFINITIONS & INSTANCES
// ════════════════════════════════════════════════════════════════════════════════
// A WorkflowDef is a template (state machine). A WorkflowInstance is a running
// instance attached to a contract or set of entities.

struct WorkflowTransition {
    std::string condition;          // Lua expression
    std::string target_step_id;
    std::string event_name;         // optional: event that triggers this transition

    json toJson() const {
        json j = {{"target", target_step_id}};
        if (!condition.empty()) j["condition"] = condition;
        if (!event_name.empty()) j["event"] = event_name;
        return j;
    }

    static WorkflowTransition fromJson(const json& j) {
        WorkflowTransition wt;
        wt.condition = j.value("condition", "");
        wt.target_step_id = j["target"];
        wt.event_name = j.value("event", "");
        return wt;
    }
};

struct WorkflowStep {
    std::string id;
    std::string label;
    std::string entry_script;       // Lua to run when entering this step
    std::string exit_script;        // Lua to run when leaving this step
    std::vector<WorkflowTransition> transitions;

    json toJson() const {
        json j = {{"id", id}, {"label", label}};
        if (!entry_script.empty()) j["entry_script"] = entry_script;
        if (!exit_script.empty()) j["exit_script"] = exit_script;
        j["transitions"] = json::array();
        for (auto& t : transitions) j["transitions"].push_back(t.toJson());
        return j;
    }

    static WorkflowStep fromJson(const json& j) {
        WorkflowStep ws;
        ws.id = j["id"];
        ws.label = j.value("label", ws.id);
        ws.entry_script = j.value("entry_script", "");
        ws.exit_script = j.value("exit_script", "");
        if (j.contains("transitions"))
            for (auto& t : j["transitions"])
                ws.transitions.push_back(WorkflowTransition::fromJson(t));
        return ws;
    }
};

struct WorkflowDef {
    std::string id;
    std::string label;
    std::string initial_step_id;
    std::string terminal_step_id;   // reaching this = complete
    std::vector<WorkflowStep> steps;

    const WorkflowStep* findStep(const std::string& step_id) const {
        for (auto& s : steps) if (s.id == step_id) return &s;
        return nullptr;
    }

    json toJson() const {
        json j = {{"id", id}, {"label", label},
                  {"initial_step", initial_step_id}, {"terminal_step", terminal_step_id}};
        j["steps"] = json::array();
        for (auto& s : steps) j["steps"].push_back(s.toJson());
        return j;
    }

    static WorkflowDef fromJson(const json& j) {
        WorkflowDef wd;
        wd.id = j["id"];
        wd.label = j.value("label", wd.id);
        wd.initial_step_id = j["initial_step"];
        wd.terminal_step_id = j.value("terminal_step", "");
        if (j.contains("steps"))
            for (auto& s : j["steps"])
                wd.steps.push_back(WorkflowStep::fromJson(s));
        return wd;
    }
};

struct WorkflowInstance {
    std::string id;
    std::string def_id;
    std::string current_step_id;
    std::string contract_id;                    // optional
    std::vector<std::string> participant_ids;
    json state;                                 // shared scratchpad
    std::string status;                         // "running", "completed", "failed", "paused"
    uint64_t started_at = 0;
    uint64_t updated_at = 0;

    json toJson() const {
        return {{"id", id}, {"def_id", def_id}, {"current_step", current_step_id},
                {"contract_id", contract_id}, {"participant_ids", participant_ids},
                {"state", state}, {"status", status},
                {"started_at", started_at}, {"updated_at", updated_at}};
    }

    static WorkflowInstance fromJson(const json& j) {
        WorkflowInstance wi;
        wi.id = j["id"];
        wi.def_id = j["def_id"];
        wi.current_step_id = j["current_step"];
        wi.contract_id = j.value("contract_id", "");
        wi.participant_ids = j.value("participant_ids", std::vector<std::string>{});
        wi.state = j.value("state", json::object());
        wi.status = j.value("status", "running");
        wi.started_at = j.value("started_at", (uint64_t)0);
        wi.updated_at = j.value("updated_at", (uint64_t)0);
        return wi;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §24  FLOW GRAPH HELPERS
// ════════════════════════════════════════════════════════════════════════════════
// Dijkstra shortest path, BFS reachability, and subgraph extraction on the
// RelationIndex. Used for electricity distribution, truck routing, etc.

// Shortest path via Dijkstra on weighted relations
inline std::vector<std::string> dijkstraPath(
        const RelationIndex& rels,
        const std::string& from, const std::string& to,
        const std::string& relation_type,
        const std::string& weight_property) {

    // Build adjacency from relation index
    // We need to iterate all relations of the given type
    struct Edge { std::string target; double weight; };
    std::unordered_map<std::string, std::vector<Edge>> adj;

    for (auto& r : rels.relations) {
        if (r.type != relation_type) continue;
        double w = 1.0;
        auto it = r.properties.find(weight_property);
        if (it != r.properties.end()) w = it->second.asNumber();
        if (w <= 0) w = 1.0;
        adj[r.source_id].push_back({r.target_id, w});
        adj[r.target_id].push_back({r.source_id, w});  // undirected
    }

    // Dijkstra
    std::unordered_map<std::string, double> dist;
    std::unordered_map<std::string, std::string> prev;
    using PQEntry = std::pair<double, std::string>;
    std::priority_queue<PQEntry, std::vector<PQEntry>, std::greater<PQEntry>> pq;

    dist[from] = 0;
    pq.push({0, from});

    while (!pq.empty()) {
        auto [d, u] = pq.top(); pq.pop();
        if (d > dist[u]) continue;
        if (u == to) break;

        auto ait = adj.find(u);
        if (ait == adj.end()) continue;
        for (auto& [v, w] : ait->second) {
            double nd = d + w;
            if (!dist.count(v) || nd < dist[v]) {
                dist[v] = nd;
                prev[v] = u;
                pq.push({nd, v});
            }
        }
    }

    // Reconstruct path
    if (!dist.count(to)) return {};
    std::vector<std::string> path;
    for (std::string cur = to; !cur.empty(); cur = prev.count(cur) ? prev[cur] : "") {
        path.push_back(cur);
        if (cur == from) break;
    }
    std::reverse(path.begin(), path.end());
    return (path.front() == from) ? path : std::vector<std::string>{};
}

// BFS reachability from a source via a given relation type
inline std::vector<std::string> bfsReachable(
        const RelationIndex& rels,
        const std::string& from,
        const std::string& relation_type,
        int max_depth = -1) {

    std::vector<std::string> result;
    std::unordered_set<std::string> visited;
    std::queue<std::pair<std::string, int>> q;
    q.push({from, 0});
    visited.insert(from);

    while (!q.empty()) {
        auto [cur, depth] = q.front(); q.pop();
        if (cur != from) result.push_back(cur);
        if (max_depth >= 0 && depth >= max_depth) continue;

        auto targets = rels.getTargets(cur, relation_type);
        for (auto& t : targets) {
            if (!visited.count(t)) {
                visited.insert(t);
                q.push({t, depth + 1});
            }
        }
    }
    return result;
}

// Extract a subgraph as JSON (for external solvers or visualization)
inline json extractFlowGraph(const RelationIndex& rels,
                               const std::string& relation_type,
                               const std::vector<std::string>& properties_to_include) {
    json nodes = json::array();
    json edges = json::array();
    std::unordered_set<std::string> node_set;

    for (auto& r : rels.relations) {
        if (r.type != relation_type) continue;
        json edge = {{"source", r.source_id}, {"target", r.target_id}};
        for (auto& prop : properties_to_include) {
            auto it = r.properties.find(prop);
            if (it != r.properties.end())
                edge[prop] = it->second.toJson();
        }
        edges.push_back(edge);
        node_set.insert(r.source_id);
        node_set.insert(r.target_id);
    }

    for (auto& n : node_set) nodes.push_back(n);
    return {{"nodes", nodes}, {"edges", edges}};
}

// ════════════════════════════════════════════════════════════════════════════════
// §19  WORLD GRAPH — TOP-LEVEL ORCHESTRATOR
// ════════════════════════════════════════════════════════════════════════════════
//
// The world model is the brain. Agents are dumb.
// pushChannelData is the main entry point.

class WorldGraph {
public:
    SchemaRegistry schemas;
    EntityStore entities;
    DataflowGraph dataflow;
    RelationIndex relations;
    EventBus events;
    LuaEngine lua;
    MutationLog mutations;
    SpatialIndex spatial_index;
    std::vector<SpatialTrigger> spatial_triggers;

    // Access control
    std::unordered_map<std::string, Principal> principals;
    std::vector<EphemeralMutation> ephemeral_mutations;

    // Resolved access policies (cached from schema JSON)
    std::unordered_map<std::string, AccessPolicy> resolved_policies;  // schema_id → policy

    // Reactive composition: intents, matching, contracts, workflows
    std::unordered_map<std::string, Intent> intents;
    std::unordered_map<std::string, std::vector<std::string>> intents_by_resource;  // resource_type → intent IDs
    std::unordered_map<std::string, std::vector<std::string>> intents_by_entity;    // entity_id → intent IDs
    std::unordered_map<std::string, MatchRule> match_rules;       // resource_type → rule
    std::unordered_map<std::string, Contract> contracts;
    std::unordered_map<std::string, WorkflowDef> workflow_defs;
    std::unordered_map<std::string, WorkflowInstance> workflow_instances;
    uint64_t next_intent_id = 1;
    uint64_t next_contract_id = 1;
    uint64_t next_workflow_id = 1;

    std::mutex mtx;

    // ── Access Resolution ────────────────────────────────────────

    // Parse and cache AccessPolicy from schema's raw JSON
    const AccessPolicy* getAccessPolicy(const std::string& schema_id) {
        auto it = resolved_policies.find(schema_id);
        if (it != resolved_policies.end()) return &it->second;

        auto* schema = schemas.get(schema_id);
        if (!schema || schema->access_policy_json.is_null()) return nullptr;

        resolved_policies[schema_id] = AccessPolicy::fromJson(schema->access_policy_json);
        return &resolved_policies[schema_id];
    }

    struct ResolvedAccess {
        AccessLevel read_level = AccessLevel::NONE;
        MutateScope write_scope = MutateScope::DENY;
    };

    // Resolve what access a principal has on an entity
    ResolvedAccess resolveAccess(const std::string& principal_id,
                                 const std::string& entity_id) {
        ResolvedAccess ra;

        // Empty principal_id = internal/system call, full access
        if (principal_id.empty()) {
            ra.read_level = AccessLevel::ADMIN;
            ra.write_scope = MutateScope::STRUCTURAL;
            return ra;
        }

        auto pit = principals.find(principal_id);
        if (pit == principals.end()) return ra;  // unknown principal = no access

        auto* entity = entities.get(entity_id);
        if (!entity) return ra;

        // Owner gets FULL access
        if (entity->owner_principal == principal_id) {
            ra.read_level = AccessLevel::FULL;
            ra.write_scope = MutateScope::PERSISTENT;
            return ra;
        }

        ra.read_level = pit->second.resolveReadLevel(entity_id, entity->schema_id);
        ra.write_scope = pit->second.resolveWriteScope(entity_id, entity->schema_id);
        return ra;
    }

    // Check if principal can read a specific property on an entity
    bool canReadProperty(const std::string& principal_id,
                          const Entity& entity, const std::string& property) {
        auto access = resolveAccess(principal_id, entity.id);
        auto* policy = getAccessPolicy(entity.schema_id);
        AccessLevel required = policy ? policy->readLevelFor(property) : AccessLevel::DETAILED;
        return static_cast<uint8_t>(access.read_level) >= static_cast<uint8_t>(required);
    }

    // Check if principal can write a specific property on an entity
    // Returns the allowed MutateScope (DENY if not allowed)
    MutateScope canWriteProperty(const std::string& principal_id,
                                  const Entity& entity, const std::string& property) {
        auto access = resolveAccess(principal_id, entity.id);
        auto* policy = getAccessPolicy(entity.schema_id);
        MutateScope required = policy ? policy->writeScopeFor(property) : MutateScope::PERSISTENT;
        if (static_cast<uint8_t>(access.write_scope) >= static_cast<uint8_t>(required))
            return access.write_scope;
        return MutateScope::DENY;
    }

    // Check if principal can push data into a channel
    bool canPushChannel(const std::string& principal_id,
                         const Entity& entity, const std::string& channel) {
        auto access = resolveAccess(principal_id, entity.id);
        auto* policy = getAccessPolicy(entity.schema_id);
        AccessLevel required = policy ? policy->pushLevelFor(channel) : AccessLevel::DETAILED;
        return static_cast<uint8_t>(access.read_level) >= static_cast<uint8_t>(required);
    }

    // Filter entity data based on access level — returns only what the caller can see
    json filterEntityForAccess(const Entity& entity, AccessLevel level) {
        if (level == AccessLevel::NONE) return json::object();

        json j = {{"id", entity.id}, {"schema_id", entity.schema_id}};

        if (static_cast<uint8_t>(level) >= static_cast<uint8_t>(AccessLevel::METADATA)) {
            j["parent_id"] = entity.parent_id;
            if (entity.position)
                j["position"] = {entity.position->x, entity.position->y, entity.position->z};
        }

        if (static_cast<uint8_t>(level) >= static_cast<uint8_t>(AccessLevel::SUMMARY)) {
            // Include only properties marked as readable at SUMMARY level
            auto* policy = getAccessPolicy(entity.schema_id);
            json props = json::object();
            for (auto& [k, v] : entity.properties) {
                AccessLevel prop_req = policy ? policy->readLevelFor(k) : AccessLevel::DETAILED;
                if (static_cast<uint8_t>(level) >= static_cast<uint8_t>(prop_req))
                    props[k] = v.toJson();
            }
            j["properties"] = props;
        }

        if (static_cast<uint8_t>(level) >= static_cast<uint8_t>(AccessLevel::DETAILED)) {
            // Include channel last-values
            json ch = json::object();
            for (auto& [name, chan] : entity.channels) {
                ch[name] = {{"last_timestamp", chan.last_timestamp}};
                if (!chan.last_value.isNil())
                    ch[name]["last_value"] = chan.last_value.toJson();
            }
            j["channels"] = ch;
            j["children"] = entity.children;
        }

        if (static_cast<uint8_t>(level) >= static_cast<uint8_t>(AccessLevel::FULL)) {
            // Include channel history
            json ch = j.value("channels", json::object());
            for (auto& [name, chan] : entity.channels) {
                json hist = json::array();
                for (auto& [ts, val] : chan.history)
                    hist.push_back({{"ts", ts}, {"value", val.toJson()}});
                ch[name]["history"] = hist;
            }
            j["channels"] = ch;

            if (entity.orientation)
                j["orientation"] = {entity.orientation->w, entity.orientation->x,
                                    entity.orientation->y, entity.orientation->z};
            if (entity.velocity)
                j["velocity"] = {entity.velocity->x, entity.velocity->y, entity.velocity->z};
            if (entity.bounds)
                j["bounds"] = {{"min", {entity.bounds->min.x, entity.bounds->min.y, entity.bounds->min.z}},
                               {"max", {entity.bounds->max.x, entity.bounds->max.y, entity.bounds->max.z}}};
        }

        return j;
    }

    // Query entities filtered by principal's access
    json queryEntitiesFiltered(const std::string& principal_id,
                                const std::string& schema_filter = "") {
        json result = json::array();
        for (auto& [eid, entity] : entities.entities) {
            if (!schema_filter.empty() && entity.schema_id != schema_filter) continue;
            auto access = resolveAccess(principal_id, eid);
            if (access.read_level == AccessLevel::NONE) continue;
            result.push_back(filterEntityForAccess(entity, access.read_level));
        }
        return result;
    }

    // ── Principal CRUD ───────────────────────────────────────────

    bool addPrincipal(const Principal& p) {
        if (principals.count(p.id)) return false;
        principals[p.id] = p;
        return true;
    }

    Principal* getPrincipal(const std::string& id) {
        auto it = principals.find(id);
        return it != principals.end() ? &it->second : nullptr;
    }

    bool removePrincipal(const std::string& id) {
        return principals.erase(id) > 0;
    }

    // ── Property Mutation (access-checked) ───────────────────────

    struct MutateResult {
        bool success = false;
        std::string error;
    };

    // Set property with access check. principal_id empty = system call.
    MutateResult setPropertyAs(const std::string& principal_id,
                                const std::string& entity_id,
                                const std::string& key, const Value& value) {
        MutateResult r;
        auto* entity = entities.get(entity_id);
        if (!entity) { r.error = "entity not found"; return r; }

        auto scope = canWriteProperty(principal_id, *entity, key);
        if (scope == MutateScope::DENY) {
            r.error = "access denied: cannot write property '" + key + "'";
            return r;
        }
        if (scope == MutateScope::EPHEMERAL) {
            r.error = "access denied: only ephemeral writes allowed, use setPropertyEphemeral";
            return r;
        }

        // Validate against schema constraints
        auto* schema = schemas.get(entity->schema_id);
        if (schema) {
            auto* pd = schema->findProperty(key);
            if (pd && !pd->validate(value)) {
                r.error = "validation failed for property '" + key + "'";
                return r;
            }
        }

        entity->setProperty(key, value);

        Mutation m;
        m.type = MutationType::SET_PROPERTY;
        m.entity_id = entity_id;
        m.key = key;
        m.value = value;
        mutations.record(m);

        // Push change to entity's output channel so physical device receives it
        entity->pushOutput("property_change", Value::jsonVal({
            {"property", key}, {"value", value.toJson()},
            {"source_principal", principal_id}
        }));

        r.success = true;
        return r;
    }

    // Set property with TTL — auto-reverts after ttl_ms
    MutateResult setPropertyEphemeral(const std::string& principal_id,
                                       const std::string& entity_id,
                                       const std::string& key, const Value& value,
                                       uint64_t ttl_ms) {
        MutateResult r;
        auto* entity = entities.get(entity_id);
        if (!entity) { r.error = "entity not found"; return r; }

        auto scope = canWriteProperty(principal_id, *entity, key);
        if (scope == MutateScope::DENY) {
            r.error = "access denied: cannot write property '" + key + "'";
            return r;
        }

        // Save original value for revert
        Value original = entity->getProperty(key);
        uint64_t now = now_ms();

        entity->setProperty(key, value);

        Mutation m;
        m.type = MutationType::SET_PROPERTY;
        m.entity_id = entity_id;
        m.key = key;
        m.value = value;
        mutations.record(m);

        // Schedule revert
        EphemeralMutation em;
        em.id = entity_id + ":" + key + ":" + std::to_string(now);
        em.mutation = m;
        em.original_value = original;
        em.applied_at = now;
        em.expires_at = now + ttl_ms;
        em.principal_id = principal_id;
        ephemeral_mutations.push_back(em);

        // Push to output channel
        entity->pushOutput("property_change", Value::jsonVal({
            {"property", key}, {"value", value.toJson()},
            {"ephemeral", true}, {"ttl_ms", ttl_ms},
            {"source_principal", principal_id}
        }));

        r.success = true;
        return r;
    }

    // Tick — revert expired ephemeral mutations
    void tickEphemerals() {
        uint64_t now = now_ms();
        for (auto& em : ephemeral_mutations) {
            if (em.reverted || em.expires_at > now) continue;
            em.reverted = true;

            auto* entity = entities.get(em.mutation.entity_id);
            if (!entity) continue;

            // Revert to original value
            if (em.original_value.isNil())
                entity->properties.erase(em.mutation.key);
            else
                entity->setProperty(em.mutation.key, em.original_value);

            Mutation revert_m;
            revert_m.type = MutationType::SET_PROPERTY;
            revert_m.entity_id = em.mutation.entity_id;
            revert_m.key = em.mutation.key;
            revert_m.value = em.original_value;
            mutations.record(revert_m);

            // Notify output channel of revert
            entity->pushOutput("property_change", Value::jsonVal({
                {"property", em.mutation.key},
                {"value", em.original_value.toJson()},
                {"reverted_from_ephemeral", true}
            }));
        }

        // Clean up old reverted entries
        ephemeral_mutations.erase(
            std::remove_if(ephemeral_mutations.begin(), ephemeral_mutations.end(),
                           [now](const EphemeralMutation& em) {
                               return em.reverted && em.expires_at + 60000 < now;  // keep 60s after revert
                           }),
            ephemeral_mutations.end());
    }

    // ── Intent CRUD ──────────────────────────────────────────────

    std::string createIntent(const std::string& entity_id,
                              const std::string& resource_type,
                              Intent::Direction direction,
                              const json& provisions = json::object(),
                              const json& requirements = json::object(),
                              float quantity = 1.0f,
                              uint64_t expires_at = 0,
                              int priority = 0) {
        if (!entities.get(entity_id)) return "";

        Intent intent;
        intent.id = "intent-" + std::to_string(next_intent_id++);
        intent.entity_id = entity_id;
        intent.resource_type = resource_type;
        intent.direction = direction;
        intent.provisions = provisions;
        intent.requirements = requirements;
        intent.quantity = quantity;
        intent.status = "active";
        intent.created_at = now_ms();
        intent.expires_at = expires_at;
        intent.priority = priority;

        intents[intent.id] = intent;
        intents_by_resource[resource_type].push_back(intent.id);
        intents_by_entity[entity_id].push_back(intent.id);

        events.emit("intent.created", entity_id,
                     Value::jsonVal({{"intent_id", intent.id}, {"resource_type", resource_type},
                                     {"direction", direction == Intent::OFFER ? "offer" : "need"}}));
        return intent.id;
    }

    Intent* getIntent(const std::string& id) {
        auto it = intents.find(id);
        return it != intents.end() ? &it->second : nullptr;
    }

    void cancelIntent(const std::string& id) {
        auto* intent = getIntent(id);
        if (intent && intent->isActive()) {
            intent->status = "cancelled";
            events.emit("intent.cancelled", intent->entity_id,
                         Value::jsonVal({{"intent_id", id}}));
        }
    }

    std::vector<const Intent*> getIntentsForEntity(const std::string& entity_id) const {
        std::vector<const Intent*> result;
        auto it = intents_by_entity.find(entity_id);
        if (it == intents_by_entity.end()) return result;
        for (auto& iid : it->second) {
            auto iit = intents.find(iid);
            if (iit != intents.end() && iit->second.isActive())
                result.push_back(&iit->second);
        }
        return result;
    }

    // ── Match Rules ─────────────────────────────────────────────

    void addMatchRule(const MatchRule& rule) {
        match_rules[rule.resource_type] = rule;
    }

    // ── Matching Engine ─────────────────────────────────────────
    // Scans active intents for a resource type, finds compatible
    // OFFER/NEED pairs, optionally forms contracts automatically.

    struct MatchCandidate {
        std::string offer_intent_id;
        std::string need_intent_id;
        double score = 0.0;
        float distance = -1.0f;
    };

    std::vector<MatchCandidate> runMatching(const std::string& resource_type) {
        std::vector<MatchCandidate> results;

        auto rule_it = match_rules.find(resource_type);
        if (rule_it == match_rules.end()) return results;
        auto& rule = rule_it->second;

        // Collect active offers and needs
        std::vector<Intent*> offers, needs;
        auto res_it = intents_by_resource.find(resource_type);
        if (res_it == intents_by_resource.end()) return results;

        for (auto& iid : res_it->second) {
            auto* intent = getIntent(iid);
            if (!intent || !intent->isActive()) continue;
            if (intent->isExpired()) { intent->status = "expired"; continue; }
            if (intent->direction == Intent::OFFER) offers.push_back(intent);
            else needs.push_back(intent);
        }

        // For each need, find compatible offers
        for (auto* need : needs) {
            for (auto* offer : offers) {
                if (offer->entity_id == need->entity_id) continue;  // can't match self

                // Check all field comparisons
                bool compatible = true;
                for (auto& fc : rule.field_comparisons) {
                    if (!fc.evaluate(offer->provisions, need->requirements)) {
                        compatible = false;
                        break;
                    }
                }
                if (!compatible) continue;

                // Distance check
                float dist = -1.0f;
                if (rule.max_distance > 0 || rule.spatial_preference) {
                    auto* oe = entities.get(offer->entity_id);
                    auto* ne = entities.get(need->entity_id);
                    if (oe && ne && oe->position && ne->position) {
                        dist = vec3_distance(*oe->position, *ne->position);
                        if (rule.max_distance > 0 && dist > rule.max_distance)
                            continue;
                    }
                }

                // Score (higher = better)
                double score = static_cast<double>(offer->priority + need->priority);
                if (rule.spatial_preference && dist >= 0)
                    score += 1000.0 / (1.0 + dist);  // closer = higher score

                // Quantity check
                float match_qty = std::min(offer->quantity, need->quantity);
                if (match_qty <= 0) continue;

                results.push_back({offer->id, need->id, score, dist});
            }
        }

        // Sort by score descending
        std::sort(results.begin(), results.end(),
                  [](const MatchCandidate& a, const MatchCandidate& b) {
                      return a.score > b.score;
                  });

        // Auto-contract: form contracts for top matches (greedy, no double-matching)
        if (rule.auto_contract) {
            std::unordered_set<std::string> used;
            for (auto& mc : results) {
                if (used.count(mc.offer_intent_id) || used.count(mc.need_intent_id))
                    continue;
                formContract(mc.offer_intent_id, mc.need_intent_id, rule);
                used.insert(mc.offer_intent_id);
                used.insert(mc.need_intent_id);
            }
        }

        return results;
    }

    // Run matching across all resource types with active intents
    void runMatchingAll() {
        std::unordered_set<std::string> types;
        for (auto& [rt, _] : intents_by_resource) types.insert(rt);
        for (auto& rt : types) runMatching(rt);
    }

    // ── Contract Formation ──────────────────────────────────────

    std::string formContract(const std::string& offer_intent_id,
                              const std::string& need_intent_id,
                              const MatchRule& rule) {
        auto* offer = getIntent(offer_intent_id);
        auto* need = getIntent(need_intent_id);
        if (!offer || !need) return "";

        Contract c;
        c.id = "contract-" + std::to_string(next_contract_id++);
        c.party_ids = {offer->entity_id, need->entity_id};
        c.intent_ids = {offer_intent_id, need_intent_id};
        c.resource_type = offer->resource_type;
        c.status = "active";
        c.created_at = now_ms();

        // Merge terms from provisions + requirements
        c.terms = json::object();
        for (auto& [k, v] : offer->provisions.items())
            c.terms["offer_" + k] = v;
        for (auto& [k, v] : need->requirements.items())
            c.terms["need_" + k] = v;
        c.terms["matched_quantity"] = std::min(offer->quantity, need->quantity);

        // Mark intents as matched
        offer->status = "matched";
        need->status = "matched";

        // Deduct matched quantity
        float match_qty = std::min(offer->quantity, need->quantity);
        offer->quantity -= match_qty;
        need->quantity -= match_qty;

        // Create "bound_by" relations
        for (auto& party : c.party_ids)
            relations.add({.type = "bound_by", .source_id = party, .target_id = c.id});

        contracts[c.id] = c;

        // Emit event
        events.emit("contract.formed", c.id,
                     Value::jsonVal(c.toJson()));

        // Notify both parties via output channel
        for (auto& party : c.party_ids) {
            auto* entity = entities.get(party);
            if (entity)
                entity->pushOutput("contract", Value::jsonVal({
                    {"event", "formed"}, {"contract_id", c.id},
                    {"terms", c.terms}, {"parties", c.party_ids}
                }));
        }

        // Start workflow if configured
        if (!rule.workflow_def_id.empty()) {
            auto wf_id = startWorkflow(rule.workflow_def_id, c.id, c.party_ids);
            contracts[c.id].workflow_instance_id = wf_id;
        }

        return c.id;
    }

    Contract* getContract(const std::string& id) {
        auto it = contracts.find(id);
        return it != contracts.end() ? &it->second : nullptr;
    }

    void updateContractStatus(const std::string& id, const std::string& status) {
        auto* c = getContract(id);
        if (!c) return;
        c->status = status;
        events.emit("contract." + status, id, Value::jsonVal(c->toJson()));

        // Notify parties
        for (auto& party : c->party_ids) {
            auto* entity = entities.get(party);
            if (entity)
                entity->pushOutput("contract", Value::jsonVal({
                    {"event", status}, {"contract_id", id}
                }));
        }

        // If fulfilled, mark intents as fulfilled
        if (status == "fulfilled") {
            for (auto& iid : c->intent_ids) {
                auto* intent = getIntent(iid);
                if (intent) intent->status = "fulfilled";
            }
        }
    }

    // ── Workflow Execution ───────────────────────────────────────

    void addWorkflowDef(const WorkflowDef& def) {
        workflow_defs[def.id] = def;
    }

    std::string startWorkflow(const std::string& def_id,
                               const std::string& contract_id = "",
                               const std::vector<std::string>& participants = {}) {
        auto def_it = workflow_defs.find(def_id);
        if (def_it == workflow_defs.end()) return "";

        WorkflowInstance wi;
        wi.id = "wf-" + std::to_string(next_workflow_id++);
        wi.def_id = def_id;
        wi.current_step_id = def_it->second.initial_step_id;
        wi.contract_id = contract_id;
        wi.participant_ids = participants;
        wi.state = json::object();
        wi.status = "running";
        wi.started_at = now_ms();
        wi.updated_at = wi.started_at;

        workflow_instances[wi.id] = wi;

        events.emit("workflow.started", wi.id,
                     Value::jsonVal({{"workflow_id", wi.id}, {"def_id", def_id},
                                     {"contract_id", contract_id}}));

        // Execute entry script of initial step
        auto* step = def_it->second.findStep(wi.current_step_id);
        if (step && !step->entry_script.empty())
            executeWorkflowScript(wi.id, step->entry_script);

        return wi.id;
    }

    WorkflowInstance* getWorkflowInstance(const std::string& id) {
        auto it = workflow_instances.find(id);
        return it != workflow_instances.end() ? &it->second : nullptr;
    }

    // Advance a workflow: check transitions, move to next step if condition met
    bool advanceWorkflow(const std::string& workflow_id,
                          const std::string& triggered_event = "") {
        auto* wi = getWorkflowInstance(workflow_id);
        if (!wi || wi->status != "running") return false;

        auto def_it = workflow_defs.find(wi->def_id);
        if (def_it == workflow_defs.end()) return false;

        auto* current_step = def_it->second.findStep(wi->current_step_id);
        if (!current_step) return false;

        // Check transitions
        for (auto& trans : current_step->transitions) {
            // Event-triggered transition
            if (!trans.event_name.empty() && trans.event_name != triggered_event)
                continue;

            // Condition check (Lua expression evaluated against workflow state)
            if (!trans.condition.empty()) {
                // Build a temporary entity-like context from workflow state
                Entity dummy;
                dummy.id = workflow_id;
                dummy.schema_id = "workflow";
                // Copy workflow state as properties
                for (auto& [k, v] : wi->state.items()) {
                    if (v.is_number())
                        dummy.properties[k] = Value::number(v.get<double>());
                    else if (v.is_boolean())
                        dummy.properties[k] = Value::boolean(v.get<bool>());
                    else if (v.is_string())
                        dummy.properties[k] = Value::string(v.get<std::string>());
                }
                if (!lua.evaluateCondition(trans.condition, dummy))
                    continue;
            }

            // Transition fires!
            // Run exit script of current step
            if (!current_step->exit_script.empty())
                executeWorkflowScript(workflow_id, current_step->exit_script);

            // Move to next step
            std::string prev_step = wi->current_step_id;
            wi->current_step_id = trans.target_step_id;
            wi->updated_at = now_ms();

            events.emit("workflow.step", workflow_id,
                         Value::jsonVal({{"workflow_id", workflow_id},
                                         {"from", prev_step}, {"to", trans.target_step_id}}));

            // Notify participants
            for (auto& pid : wi->participant_ids) {
                auto* pe = entities.get(pid);
                if (pe)
                    pe->pushOutput("workflow", Value::jsonVal({
                        {"workflow_id", workflow_id}, {"step", trans.target_step_id},
                        {"state", wi->state}
                    }));
            }

            // Check if terminal
            if (trans.target_step_id == def_it->second.terminal_step_id) {
                wi->status = "completed";
                events.emit("workflow.completed", workflow_id,
                             Value::jsonVal({{"workflow_id", workflow_id}}));

                // If contract-bound, mark contract fulfilled
                if (!wi->contract_id.empty())
                    updateContractStatus(wi->contract_id, "fulfilled");
                return true;
            }

            // Run entry script of new step
            auto* new_step = def_it->second.findStep(trans.target_step_id);
            if (new_step && !new_step->entry_script.empty())
                executeWorkflowScript(workflow_id, new_step->entry_script);

            return true;
        }

        return false;  // no transition fired
    }

    // ── Tick Methods ────────────────────────────────────────────

    // Tick contracts: expire overdue contracts
    void tickContracts() {
        uint64_t now = now_ms();
        for (auto& [id, c] : contracts) {
            if (c.status == "active" && c.isExpired()) {
                updateContractStatus(id, "expired");
            }
        }
    }

    // Tick workflows: evaluate transitions on all running workflows
    void tickWorkflows() {
        for (auto& [id, wi] : workflow_instances) {
            if (wi.status == "running")
                advanceWorkflow(id);
        }
    }

    // Tick expired intents
    void tickIntents() {
        for (auto& [id, intent] : intents) {
            if (intent.isActive() && intent.isExpired())
                intent.status = "expired";
        }
    }

    // Master tick — call periodically from main loop
    void tickAll() {
        tickEphemerals();
        tickIntents();
        tickContracts();
        tickWorkflows();
    }

    // ── Flow Graph Queries ──────────────────────────────────────

    std::vector<std::string> shortestPath(const std::string& from, const std::string& to,
                                            const std::string& relation_type,
                                            const std::string& weight_property = "distance") {
        return dijkstraPath(relations, from, to, relation_type, weight_property);
    }

    std::vector<std::string> reachable(const std::string& from,
                                        const std::string& relation_type,
                                        int max_depth = -1) {
        return bfsReachable(relations, from, relation_type, max_depth);
    }

    json getFlowGraph(const std::string& relation_type,
                       const std::vector<std::string>& properties = {}) {
        return extractFlowGraph(relations, relation_type, properties);
    }

    // ── Schema CRUD ──────────────────────────────────────────────

    bool registerSchema(const Schema& s) {
        return schemas.add(s);
    }

    bool registerSchemaFromJson(const json& j) {
        return schemas.add(Schema::fromJson(j));
    }

    const Schema* getSchema(const std::string& id) const {
        return schemas.get(id);
    }

    // ── Entity CRUD ──────────────────────────────────────────────

    Entity* createEntity(const std::string& id, const std::string& schema_id,
                         const std::string& parent_id = "",
                         const std::unordered_map<std::string, Value>& props = {},
                         const std::string& owner_principal = "") {
        auto* schema = schemas.get(schema_id);
        if (!schema) return nullptr;

        // Validate parent allows this child schema
        if (!parent_id.empty()) {
            auto* parent = entities.get(parent_id);
            if (parent) {
                auto* parent_schema = schemas.get(parent->schema_id);
                if (parent_schema && !parent_schema->allowed_children.empty()) {
                    bool allowed = false;
                    for (auto& ac : parent_schema->allowed_children)
                        if (ac == schema_id || ac == "*") { allowed = true; break; }
                    if (!allowed) return nullptr;
                }
            }
        }

        auto* e = entities.create(id, schema_id, parent_id, *schema);
        if (!e) return nullptr;

        e->owner_principal = owner_principal;

        // Apply user-provided properties
        for (auto& [k, v] : props) {
            auto* pd = schema->findProperty(k);
            if (pd && pd->validate(v))
                e->properties[k] = v;
            else if (!pd)
                e->properties[k] = v;  // ad-hoc properties allowed
        }

        // Validate required properties
        for (auto& pd : schema->properties) {
            if (pd.required && !e->hasProperty(pd.name)) {
                entities.remove(id);
                return nullptr;
            }
        }

        // Add to spatial index if spatial
        if (schema->hasTrait("spatial") && e->position)
            spatial_index.update(id, *e->position);

        return e;
    }

    Entity* getEntity(const std::string& id) {
        return entities.get(id);
    }

    bool removeEntity(const std::string& id) {
        spatial_index.remove(id);
        return entities.remove(id);
    }

    // ── Channel Data Push — THE MAIN ENTRY POINT ─────────────────

    struct PushResult {
        std::vector<Mutation> applied_mutations;
        std::vector<ContextPush> context_pushes;
        std::vector<Event> emitted_events;
        bool success = false;
        std::string error;
    };

    PushResult pushChannelData(const std::string& entity_id,
                                const std::string& channel_name,
                                const Value& data,
                                const std::string& principal_id = "") {
        PushResult result;
        auto* entity = entities.get(entity_id);
        if (!entity) { result.error = "entity not found"; return result; }

        // Step 0: Check ingress permission
        if (!principal_id.empty() && !canPushChannel(principal_id, *entity, channel_name)) {
            result.error = "access denied: cannot push to channel '" + channel_name + "'";
            return result;
        }

        auto ch_it = entity->channels.find(channel_name);
        if (ch_it == entity->channels.end()) { result.error = "channel not found"; return result; }

        auto& channel = ch_it->second;
        uint64_t ts = now_ms();

        // 1. Store in channel history
        channel.push(data, ts);

        Mutation ch_mut;
        ch_mut.type = MutationType::PUSH_CHANNEL;
        ch_mut.entity_id = entity_id;
        ch_mut.key = channel_name;
        ch_mut.value = data;
        mutations.record(ch_mut);
        result.applied_mutations.push_back(ch_mut);

        // 2. If the data contains position, update entity position + spatial index
        if (data.type == ValueType::VEC3) {
            entity->position = data.vec3_val;
            entity->updated_at = ts;
            spatial_index.update(entity_id, data.vec3_val);
        } else if (data.type == ValueType::JSON_VAL && data.json_val.contains("position")) {
            auto& p = data.json_val["position"];
            if (p.is_array() && p.size() >= 3) {
                Vec3f pos{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
                entity->position = pos;
                entity->updated_at = ts;
                spatial_index.update(entity_id, pos);
            }
        }

        // Also extract velocity if present
        if (data.type == ValueType::JSON_VAL && data.json_val.contains("velocity")) {
            auto& v = data.json_val["velocity"];
            if (v.is_array() && v.size() >= 3)
                entity->velocity = Vec3f{v[0].get<float>(), v[1].get<float>(), v[2].get<float>()};
        }

        // 3. Evaluate spatial triggers if entity is mobile
        auto* schema = schemas.get(entity->schema_id);
        if (schema && schema->hasTrait("mobile") && entity->position) {
            auto pushes = evaluateSpatialTriggers(*entity);
            for (auto& cp : pushes) {
                entity->pushOutput(cp.output_channel, Value::jsonVal(cp.toJson()));
                result.context_pushes.push_back(std::move(cp));
            }
        }

        // 4. Process through dataflow pipeline if channel has one
        if (!channel.def.pipeline_id.empty()) {
            auto node_it = dataflow.nodes.find(channel.def.pipeline_id);
            if (node_it != dataflow.nodes.end()) {
                json pipeline_output = executeProcessor(node_it->second, data, *entity);

                // Apply mutations from processor output
                if (pipeline_output.contains("_mutations")) {
                    for (auto& mj : pipeline_output["_mutations"]) {
                        Mutation m;
                        m.type = MutationType::SET_PROPERTY;
                        m.entity_id = mj.value("entity_id", entity_id);
                        m.key = mj["key"];
                        if (mj["value"].is_number())
                            m.value = Value::number(mj["value"].get<double>());
                        else if (mj["value"].is_string())
                            m.value = Value::string(mj["value"].get<std::string>());
                        else
                            m.value = Value::jsonVal(mj["value"]);

                        applyMutation(m);
                        result.applied_mutations.push_back(m);
                    }
                }

                // Propagate downstream through dataflow edges
                propagateDataflow(node_it->second.id, pipeline_output, *entity, result);
            }
        }

        // 5. Evaluate rules
        if (schema) {
            for (auto& rule : schema->rules) {
                if (rule.trigger_property == "*" || rule.trigger_property == channel_name) {
                    if (lua.evaluateCondition(rule.condition, *entity)) {
                        auto lua_result = lua.executeRule(rule.script, *entity, &entities);
                        if (lua_result.success) {
                            // Self-mutations (backward compat)
                            for (auto& m : lua_result.mutations) {
                                applyMutation(m);
                                result.applied_mutations.push_back(m);
                            }

                            // Cross-entity mutations — update target + push to output
                            for (auto& cm : lua_result.cross_mutations) {
                                auto* target = entities.get(cm.entity_id);
                                if (!target) continue;

                                // Access check: source entity's owner must have write access
                                auto scope = canWriteProperty(entity->owner_principal, *target, cm.key);
                                if (scope == MutateScope::DENY) continue;

                                if (cm.ephemeral && cm.ttl_ms > 0) {
                                    // Ephemeral mutation with TTL
                                    Value original = target->getProperty(cm.key);
                                    target->setProperty(cm.key, cm.value);

                                    Mutation m;
                                    m.type = MutationType::SET_PROPERTY;
                                    m.entity_id = cm.entity_id;
                                    m.key = cm.key;
                                    m.value = cm.value;
                                    mutations.record(m);
                                    result.applied_mutations.push_back(m);

                                    // Schedule revert
                                    uint64_t now = now_ms();
                                    EphemeralMutation em;
                                    em.id = cm.entity_id + ":" + cm.key + ":" + std::to_string(now);
                                    em.mutation = m;
                                    em.original_value = original;
                                    em.applied_at = now;
                                    em.expires_at = now + cm.ttl_ms;
                                    em.principal_id = entity->owner_principal;
                                    ephemeral_mutations.push_back(em);
                                } else {
                                    // Permanent mutation
                                    if (scope == MutateScope::EPHEMERAL) continue;  // only ephemeral allowed
                                    target->setProperty(cm.key, cm.value);

                                    Mutation m;
                                    m.type = MutationType::SET_PROPERTY;
                                    m.entity_id = cm.entity_id;
                                    m.key = cm.key;
                                    m.value = cm.value;
                                    mutations.record(m);
                                    result.applied_mutations.push_back(m);
                                }

                                // Push to target entity's output channel so the device acts
                                target->pushOutput("property_change", Value::jsonVal({
                                    {"property", cm.key}, {"value", cm.value.toJson()},
                                    {"source_entity", entity_id},
                                    {"ephemeral", cm.ephemeral}
                                }));
                            }

                            // Output pushes to other entities
                            for (auto& op : lua_result.output_pushes) {
                                auto* target = entities.get(op.entity_id);
                                if (target)
                                    target->pushOutput(op.channel, op.value);
                            }

                            // Events
                            for (auto& [ename, payload] : lua_result.events) {
                                events.emit(ename, entity_id, payload);
                            }
                        }
                    }
                }
            }
        }

        result.success = true;
        return result;
    }

    // ── Spatial Trigger Evaluation ───────────────────────────────

    std::vector<ContextPush> evaluateSpatialTriggers(const Entity& source) {
        std::vector<ContextPush> pushes;
        if (!source.position) return pushes;

        auto* schema = schemas.get(source.schema_id);
        if (!schema) return pushes;

        for (auto& trigger : spatial_triggers) {
            if (trigger.source_schema != source.schema_id) continue;

            std::vector<std::string> candidates;

            switch (trigger.type) {
                case SpatialTriggerType::PROXIMITY:
                    candidates = spatial_index.queryRadius(*source.position, trigger.threshold, entities);
                    break;

                case SpatialTriggerType::PATH_INTERSECTION:
                case SpatialTriggerType::AHEAD_ON_ROUTE: {
                    Vec3f dir = source.velocity.value_or(Vec3f{0, 0, 0});
                    float speed = vec3_length(dir);
                    if (speed < 0.01f) continue;
                    float dist = speed * trigger.lookahead;
                    candidates = spatial_index.queryPath(*source.position, dir, dist,
                                                         trigger.threshold, entities);
                    break;
                }

                case SpatialTriggerType::ENTERING_REGION:
                case SpatialTriggerType::LEAVING_REGION:
                    // Check all entities with bounds of the target schema
                    for (auto* te : entities.queryBySchema(trigger.target_schema)) {
                        if (te->bounds && te->bounds->contains(*source.position))
                            candidates.push_back(te->id);
                    }
                    break;
            }

            // Filter to target schema and build matches
            ContextPush cp;
            cp.trigger_id = trigger.id;
            cp.source_entity_id = source.id;
            cp.output_channel = trigger.output_channel;
            cp.timestamp = now_ms();

            for (auto& cand_id : candidates) {
                if (cand_id == source.id) continue;
                auto* target = entities.get(cand_id);
                if (!target || target->schema_id != trigger.target_schema) continue;

                ContextMatch match;
                match.target_entity_id = cand_id;
                match.distance = target->position
                    ? vec3_distance(*source.position, *target->position)
                    : -1.0f;

                // Time to contact
                if (source.velocity && target->position) {
                    Vec3f to_target = vec3_sub(*target->position, *source.position);
                    float speed = vec3_length(*source.velocity);
                    match.time_to_contact = speed > 0.01f ? match.distance / speed : -1.0f;
                } else {
                    match.time_to_contact = -1.0f;
                }

                // Bearing
                if (target->position) {
                    match.bearing = vec3_normalize(vec3_sub(*target->position, *source.position));
                }

                // Include requested target properties
                for (auto& prop_name : trigger.include_target_props) {
                    if (target->hasProperty(prop_name))
                        match.target_props[prop_name] = target->getProperty(prop_name);
                }

                cp.matches.push_back(std::move(match));
            }

            if (!cp.matches.empty())
                pushes.push_back(std::move(cp));
        }

        return pushes;
    }

    // ── Pending Output Retrieval ─────────────────────────────────
    // Called by the transport layer (HTTP/WebSocket) to get data to send to agents

    std::deque<std::pair<std::string, Value>> drainOutputs(const std::string& entity_id) {
        auto* e = entities.get(entity_id);
        if (!e) return {};
        std::deque<std::pair<std::string, Value>> outputs;
        std::swap(outputs, e->output_queue);
        return outputs;
    }

    // ── Spatial Queries ──────────────────────────────────────────

    std::vector<Entity*> spatialQueryRadius(const Vec3f& center, float radius) {
        auto ids = spatial_index.queryRadius(center, radius, entities);
        std::vector<Entity*> result;
        for (auto& id : ids)
            if (auto* e = entities.get(id))
                result.push_back(e);
        return result;
    }

    std::vector<Entity*> spatialQueryPath(const Vec3f& origin, const Vec3f& dir,
                                           float dist, float radius) {
        auto ids = spatial_index.queryPath(origin, dir, dist, radius, entities);
        std::vector<Entity*> result;
        for (auto& id : ids)
            if (auto* e = entities.get(id))
                result.push_back(e);
        return result;
    }

    // ── Serialization ────────────────────────────────────────────

    json toJson() const {
        json j;
        j["schemas"] = schemas.toJson();
        j["entities"] = entities.toJson();
        j["dataflow"] = dataflow.toJson();

        j["spatial_triggers"] = json::array();
        for (auto& st : spatial_triggers) j["spatial_triggers"].push_back(st.toJson());

        j["relations"] = json::array();
        for (auto& r : relations.relations) j["relations"].push_back(r.toJson());

        j["event_defs"] = json::object();
        for (auto& [name, def] : events.defs) j["event_defs"][name] = def.toJson();

        j["principals"] = json::object();
        for (auto& [id, p] : principals) j["principals"][id] = p.toJson();

        j["ephemeral_mutations"] = json::array();
        for (auto& em : ephemeral_mutations)
            if (!em.reverted) j["ephemeral_mutations"].push_back(em.toJson());

        // Reactive composition
        j["intents"] = json::object();
        for (auto& [id, i] : intents) j["intents"][id] = i.toJson();

        j["match_rules"] = json::object();
        for (auto& [rt, mr] : match_rules) j["match_rules"][rt] = mr.toJson();

        j["contracts"] = json::object();
        for (auto& [id, c] : contracts) j["contracts"][id] = c.toJson();

        j["workflow_defs"] = json::object();
        for (auto& [id, wd] : workflow_defs) j["workflow_defs"][id] = wd.toJson();

        j["workflow_instances"] = json::object();
        for (auto& [id, wi] : workflow_instances) j["workflow_instances"][id] = wi.toJson();

        return j;
    }

    void fromJson(const json& j) {
        if (j.contains("schemas"))
            for (auto& [id, sj] : j["schemas"].items())
                schemas.add(Schema::fromJson(sj));

        // Entities need schemas registered first
        if (j.contains("entities"))
            for (auto& [id, ej] : j["entities"].items()) {
                std::string schema_id = ej["schema_id"];
                std::string parent_id = ej.value("parent_id", "");
                std::string owner = ej.value("owner_principal", "");
                std::unordered_map<std::string, Value> props;
                if (ej.contains("properties"))
                    for (auto& [k, vj] : ej["properties"].items())
                        props[k] = Value::fromJson(vj);
                createEntity(id, schema_id, parent_id, props, owner);
            }

        if (j.contains("dataflow")) {
            auto& df = j["dataflow"];
            if (df.contains("nodes"))
                for (auto& [id, nj] : df["nodes"].items())
                    dataflow.addNode(DataflowNode::fromJson(nj));
            if (df.contains("edges"))
                for (auto& [id, ej] : df["edges"].items())
                    dataflow.addEdge(DataflowEdge::fromJson(ej));
        }

        if (j.contains("spatial_triggers"))
            for (auto& stj : j["spatial_triggers"])
                spatial_triggers.push_back(SpatialTrigger::fromJson(stj));

        if (j.contains("event_defs"))
            for (auto& [name, def] : j["event_defs"].items())
                events.registerDef({name, def.value("schema_id", ""),
                                    def.value("payload_schema", json::object()),
                                    def.value("severity", "info")});

        if (j.contains("principals"))
            for (auto& [id, pj] : j["principals"].items())
                principals[id] = Principal::fromJson(pj);

        // Reactive composition
        if (j.contains("intents"))
            for (auto& [id, ij] : j["intents"].items()) {
                Intent intent = Intent::fromJson(ij);
                intents[id] = intent;
                intents_by_resource[intent.resource_type].push_back(id);
                intents_by_entity[intent.entity_id].push_back(id);
            }

        if (j.contains("match_rules"))
            for (auto& [rt, mrj] : j["match_rules"].items())
                match_rules[rt] = MatchRule::fromJson(mrj);

        if (j.contains("contracts"))
            for (auto& [id, cj] : j["contracts"].items())
                contracts[id] = Contract::fromJson(cj);

        if (j.contains("workflow_defs"))
            for (auto& [id, wdj] : j["workflow_defs"].items())
                workflow_defs[id] = WorkflowDef::fromJson(wdj);

        if (j.contains("workflow_instances"))
            for (auto& [id, wij] : j["workflow_instances"].items())
                workflow_instances[id] = WorkflowInstance::fromJson(wij);
    }

private:
    // ── Internal helpers ─────────────────────────────────────────

    // Execute a Lua script in the context of a workflow instance
    void executeWorkflowScript(const std::string& workflow_id, const std::string& script) {
        auto* wi = getWorkflowInstance(workflow_id);
        if (!wi) return;

        // Build a dummy entity from workflow state so Lua can reason about it
        Entity dummy;
        dummy.id = workflow_id;
        dummy.schema_id = "workflow";
        for (auto& [k, v] : wi->state.items()) {
            if (v.is_number())
                dummy.properties[k] = Value::number(v.get<double>());
            else if (v.is_boolean())
                dummy.properties[k] = Value::boolean(v.get<bool>());
            else if (v.is_string())
                dummy.properties[k] = Value::string(v.get<std::string>());
        }
        // Add participant info
        for (size_t i = 0; i < wi->participant_ids.size(); ++i)
            dummy.properties["participant_" + std::to_string(i)] =
                Value::string(wi->participant_ids[i]);

        auto lua_result = lua.executeRule(script, dummy, &entities);
        if (lua_result.success) {
            // Apply cross-entity mutations from workflow scripts
            for (auto& cm : lua_result.cross_mutations) {
                auto* target = entities.get(cm.entity_id);
                if (!target) continue;
                target->setProperty(cm.key, cm.value);
                target->pushOutput("property_change", Value::jsonVal({
                    {"property", cm.key}, {"value", cm.value.toJson()},
                    {"source_workflow", workflow_id}
                }));
            }
            for (auto& op : lua_result.output_pushes) {
                auto* target = entities.get(op.entity_id);
                if (target) target->pushOutput(op.channel, op.value);
            }
            for (auto& [ename, payload] : lua_result.events)
                events.emit(ename, workflow_id, payload);

            // Update workflow state from Lua mutations (properties set on the dummy)
            // Scripts can set_property(workflow_id, "key", value) to update workflow state
            for (auto& cm : lua_result.cross_mutations) {
                if (cm.entity_id == workflow_id)
                    wi->state[cm.key] = cm.value.toJson()["value"];
            }
        }
    }

    void applyMutation(Mutation& m) {
        auto* e = entities.get(m.entity_id);
        if (!e) return;

        m.timestamp = now_ms();

        switch (m.type) {
            case MutationType::SET_PROPERTY:
                e->setProperty(m.key, m.value);
                break;
            case MutationType::SET_POSITION:
                if (m.value.type == ValueType::VEC3) {
                    e->position = m.value.vec3_val;
                    spatial_index.update(e->id, m.value.vec3_val);
                }
                break;
            case MutationType::SET_VELOCITY:
                if (m.value.type == ValueType::VEC3)
                    e->velocity = m.value.vec3_val;
                break;
            case MutationType::PUSH_OUTPUT:
                e->pushOutput(m.key, m.value);
                break;
            case MutationType::EMIT_EVENT:
                events.emit(m.key, m.entity_id, m.value);
                break;
            default:
                break;
        }

        mutations.record(m);
    }

    json executeProcessor(const DataflowNode& node, const Value& input, const Entity& entity) {
        json input_json;
        if (input.type == ValueType::JSON_VAL)
            input_json = input.json_val;
        else
            input_json = input.toJson();

        switch (node.processor_type) {
            case ProcessorType::BUILTIN: {
                auto& procs = builtinProcessors();
                auto it = procs.find(node.processor_ref);
                if (it != procs.end())
                    return it->second(input_json, node.processor_config, entity, entities);
                return {{"error", "unknown builtin: " + node.processor_ref}};
            }
            case ProcessorType::HTTP_SERVICE:
                // Stub: in production, this would make an HTTP POST to node.processor_ref
                // and return the JSON response. The transport layer handles this.
                return {{"_pending_http", true}, {"url", node.processor_ref},
                        {"payload", input_json}};

            case ProcessorType::WEBHOOK:
                return {{"_pending_webhook", true}, {"url", node.processor_ref},
                        {"payload", input_json}};

            case ProcessorType::LUA_INLINE: {
                auto result = lua.executeRule(node.processor_ref, entity);
                if (result.success) return {{"ok", true}};
                return {{"error", result.error}};
            }
        }
        return {};
    }

    void propagateDataflow(const std::string& source_node_id, const json& output,
                            const Entity& source_entity, PushResult& result) {
        auto out_edges = dataflow.getOutgoing(source_node_id);
        for (auto* edge : out_edges) {
            auto node_it = dataflow.nodes.find(edge->target_node_id);
            if (node_it == dataflow.nodes.end()) continue;

            // Apply transform if specified
            json transformed = output;
            if (!edge->transform.is_null()) {
                transformed = json::object();
                for (auto& [src_field, dst_field] : edge->transform.items()) {
                    if (output.contains(src_field))
                        transformed[dst_field.get<std::string>()] = output[src_field];
                }
            }

            // Check condition
            if (!edge->condition.empty()) {
                // Simplified: evaluate as Lua
                if (!lua.evaluateCondition(edge->condition, source_entity))
                    continue;
            }

            // Execute downstream node
            json downstream_output = executeProcessor(node_it->second,
                                                       Value::jsonVal(transformed),
                                                       source_entity);

            // Recurse
            propagateDataflow(node_it->second.id, downstream_output, source_entity, result);
        }
    }
};
