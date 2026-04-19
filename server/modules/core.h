// ════════════════════════════════════════════════════════════════════════════════
// Surds Module: CORE — Always included
// Math primitives, Value system, Redis, Schema, Entity, WorldGraph
// ════════════════════════════════════════════════════════════════════════════════
#pragma once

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
#include <thread>
#include <atomic>
#include <fstream>
#include <filesystem>

#include <hiredis/hiredis.h>

#ifndef ASIO_STANDALONE
#define ASIO_STANDALONE
#endif
#include <crow.h>

using json = nlohmann::json;

// ── Forward declarations for module registration ─────────────────────────────
class WorldGraph;

// Module interface: each module registers schemas, seeds demo data, adds routes,
// and contributes to the simulation tick.
struct ModuleInfo {
    std::string id;
    std::string label;
    std::function<void(WorldGraph&)> register_schemas;
    std::function<void(WorldGraph&)> seed_demo;
    std::function<void(crow::SimpleApp&, WorldGraph&, std::atomic<uint64_t>&)> register_routes;
    std::function<void(WorldGraph&, float)> simulation_tick;
    std::string gui_page_id;   // e.g. "page-hvac" — empty if no GUI page
    std::string gui_nav_label; // sidebar label
    std::string gui_nav_icon;  // SVG icon name
};

inline std::vector<ModuleInfo>& getModuleRegistry() {
    static std::vector<ModuleInfo> registry;
    return registry;
}

inline void registerModule(ModuleInfo info) {
    getModuleRegistry().push_back(std::move(info));
}

// ════════════════════════════════════════════════════════════════════════════════
// §0  MATH PRIMITIVES
// ════════════════════════════════════════════════════════════════════════════════

struct Vec3f { float x = 0, y = 0, z = 0; };
struct Quatf { float w = 1, x = 0, y = 0, z = 0; };

inline float vec3_distance(const Vec3f& a, const Vec3f& b) {
    float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx*dx + dy*dy + dz*dz);
}
inline float vec3_dot(const Vec3f& a, const Vec3f& b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
inline Vec3f vec3_sub(const Vec3f& a, const Vec3f& b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
inline Vec3f vec3_add(const Vec3f& a, const Vec3f& b) { return {a.x+b.x, a.y+b.y, a.z+b.z}; }
inline Vec3f vec3_scale(const Vec3f& v, float s) { return {v.x*s, v.y*s, v.z*s}; }
inline float vec3_length(const Vec3f& v) { return std::sqrt(v.x*v.x + v.y*v.y + v.z*v.z); }
inline Vec3f vec3_normalize(const Vec3f& v) {
    float l = vec3_length(v);
    if (l < 1e-8f) return {0,0,0};
    return {v.x/l, v.y/l, v.z/l};
}

struct AABB3f {
    Vec3f min{1e18f, 1e18f, 1e18f};
    Vec3f max{-1e18f, -1e18f, -1e18f};
    void expand(const Vec3f& p) {
        min.x = std::min(min.x, p.x); min.y = std::min(min.y, p.y); min.z = std::min(min.z, p.z);
        max.x = std::max(max.x, p.x); max.y = std::max(max.y, p.y); max.z = std::max(max.z, p.z);
    }
    Vec3f center() const { return {(min.x+max.x)*0.5f, (min.y+max.y)*0.5f, (min.z+max.z)*0.5f}; }
    Vec3f dimensions() const { return {max.x-min.x, max.y-min.y, max.z-min.z}; }
    bool contains(const Vec3f& p) const {
        return p.x >= min.x && p.x <= max.x && p.y >= min.y && p.y <= max.y && p.z >= min.z && p.z <= max.z;
    }
    bool intersectsSphere(const Vec3f& c, float r) const {
        float dx = std::max(0.0f, std::max(min.x-c.x, c.x-max.x));
        float dy = std::max(0.0f, std::max(min.y-c.y, c.y-max.y));
        float dz = std::max(0.0f, std::max(min.z-c.z, c.z-max.z));
        return dx*dx+dy*dy+dz*dz <= r*r;
    }
};

inline uint64_t now_ms() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

// ════════════════════════════════════════════════════════════════════════════════
// §1  VALUE SYSTEM
// ════════════════════════════════════════════════════════════════════════════════

enum class ValueType : uint8_t {
    NIL, STRING, NUMBER, BOOL, VEC3, QUAT, JSON_VAL, BLOB, ENTITY_REF, TIMESTAMP
};

inline const char* valueTypeName(ValueType t) {
    switch (t) {
        case ValueType::NIL: return "nil"; case ValueType::STRING: return "string";
        case ValueType::NUMBER: return "number"; case ValueType::BOOL: return "bool";
        case ValueType::VEC3: return "vec3"; case ValueType::QUAT: return "quat";
        case ValueType::JSON_VAL: return "json"; case ValueType::BLOB: return "blob";
        case ValueType::ENTITY_REF: return "entity_ref"; case ValueType::TIMESTAMP: return "timestamp";
    }
    return "unknown";
}

inline ValueType valueTypeFromString(const std::string& s) {
    if (s == "string") return ValueType::STRING; if (s == "number") return ValueType::NUMBER;
    if (s == "bool") return ValueType::BOOL; if (s == "vec3") return ValueType::VEC3;
    if (s == "quat") return ValueType::QUAT; if (s == "json") return ValueType::JSON_VAL;
    if (s == "blob") return ValueType::BLOB; if (s == "entity_ref") return ValueType::ENTITY_REF;
    if (s == "timestamp") return ValueType::TIMESTAMP; return ValueType::NIL;
}

struct Value {
    ValueType type = ValueType::NIL;
    std::string str_val; double num_val = 0.0; bool bool_val = false;
    Vec3f vec3_val; Quatf quat_val; json json_val; uint64_t ts_val = 0;

    Value() = default;
    static Value nil() { return {}; }
    static Value string(const std::string& s) { Value v; v.type=ValueType::STRING; v.str_val=s; return v; }
    static Value number(double n) { Value v; v.type=ValueType::NUMBER; v.num_val=n; return v; }
    static Value boolean(bool b) { Value v; v.type=ValueType::BOOL; v.bool_val=b; return v; }
    static Value vec3(float x, float y, float z) { Value v; v.type=ValueType::VEC3; v.vec3_val={x,y,z}; return v; }
    static Value vec3(const Vec3f& p) { Value v; v.type=ValueType::VEC3; v.vec3_val=p; return v; }
    static Value quat(float w, float x, float y, float z) { Value v; v.type=ValueType::QUAT; v.quat_val={w,x,y,z}; return v; }
    static Value jsonVal(const json& j) { Value v; v.type=ValueType::JSON_VAL; v.json_val=j; return v; }
    static Value blob(const std::string& b) { Value v; v.type=ValueType::BLOB; v.str_val=b; return v; }
    static Value entityRef(const std::string& id) { Value v; v.type=ValueType::ENTITY_REF; v.str_val=id; return v; }
    static Value timestamp(uint64_t ts) { Value v; v.type=ValueType::TIMESTAMP; v.ts_val=ts; return v; }

    bool isNil() const { return type == ValueType::NIL; }
    double asNumber() const { return type==ValueType::NUMBER ? num_val : (type==ValueType::TIMESTAMP ? (double)ts_val : 0.0); }

    json toJson() const {
        json j; j["type"] = valueTypeName(type);
        switch (type) {
            case ValueType::NIL: j["value"]=nullptr; break;
            case ValueType::STRING: j["value"]=str_val; break;
            case ValueType::NUMBER: j["value"]=num_val; break;
            case ValueType::BOOL: j["value"]=bool_val; break;
            case ValueType::VEC3: j["value"]={vec3_val.x,vec3_val.y,vec3_val.z}; break;
            case ValueType::QUAT: j["value"]={quat_val.w,quat_val.x,quat_val.y,quat_val.z}; break;
            case ValueType::JSON_VAL: j["value"]=json_val; break;
            case ValueType::BLOB: j["value"]=str_val; break;
            case ValueType::ENTITY_REF: j["value"]=str_val; break;
            case ValueType::TIMESTAMP: j["value"]=ts_val; break;
        }
        return j;
    }
    static Value fromJson(const json& j) {
        ValueType t = valueTypeFromString(j.value("type","nil"));
        switch (t) {
            case ValueType::NIL: return nil();
            case ValueType::STRING: return string(j["value"].get<std::string>());
            case ValueType::NUMBER: return number(j["value"].get<double>());
            case ValueType::BOOL: return boolean(j["value"].get<bool>());
            case ValueType::VEC3: { auto& v=j["value"]; return vec3(v[0],v[1],v[2]); }
            case ValueType::QUAT: { auto& v=j["value"]; return quat(v[0],v[1],v[2],v[3]); }
            case ValueType::JSON_VAL: return jsonVal(j["value"]);
            case ValueType::BLOB: return blob(j["value"].get<std::string>());
            case ValueType::ENTITY_REF: return entityRef(j["value"].get<std::string>());
            case ValueType::TIMESTAMP: return timestamp(j["value"].get<uint64_t>());
        }
        return nil();
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §2  REDIS CONNECTION
// ════════════════════════════════════════════════════════════════════════════════

class Redis {
    redisContext* ctx_ = nullptr;
public:
    Redis(const char* host = "127.0.0.1", int port = 6379) {
        struct timeval tv = {2, 0};
        ctx_ = redisConnectWithTimeout(host, port, tv);
        if (!ctx_ || ctx_->err) {
            fprintf(stderr, "Redis connect error: %s\n", ctx_ ? ctx_->errstr : "null");
            if (ctx_) { redisFree(ctx_); ctx_ = nullptr; }
        }
    }
    ~Redis() { if (ctx_) redisFree(ctx_); }
    bool ok() const { return ctx_ != nullptr; }

    redisReply* cmd(const char* fmt, ...) {
        if (!ctx_) return nullptr;
        va_list ap;
        va_start(ap, fmt);
        auto* r = (redisReply*)redisvCommand(ctx_, fmt, ap);
        va_end(ap);
        return r;
    }

    bool set(const std::string& key, const std::string& val) {
        auto* r = cmd("SET %s %s", key.c_str(), val.c_str());
        bool ok = r && r->type == REDIS_REPLY_STATUS;
        if (r) freeReplyObject(r);
        return ok;
    }

    std::string get(const std::string& key) {
        auto* r = cmd("GET %s", key.c_str());
        std::string val;
        if (r && r->type == REDIS_REPLY_STRING) val.assign(r->str, r->len);
        if (r) freeReplyObject(r);
        return val;
    }

    bool del(const std::string& key) {
        auto* r = cmd("DEL %s", key.c_str());
        bool ok = r && r->type == REDIS_REPLY_INTEGER;
        if (r) freeReplyObject(r);
        return ok;
    }

    void sadd(const std::string& key, const std::string& member) {
        auto* r = cmd("SADD %s %s", key.c_str(), member.c_str());
        if (r) freeReplyObject(r);
    }

    void srem(const std::string& key, const std::string& member) {
        auto* r = cmd("SREM %s %s", key.c_str(), member.c_str());
        if (r) freeReplyObject(r);
    }

    std::vector<std::string> smembers(const std::string& key) {
        std::vector<std::string> result;
        auto* r = cmd("SMEMBERS %s", key.c_str());
        if (r && r->type == REDIS_REPLY_ARRAY)
            for (size_t i = 0; i < r->elements; i++)
                if (r->element[i]->type == REDIS_REPLY_STRING)
                    result.emplace_back(r->element[i]->str, r->element[i]->len);
        if (r) freeReplyObject(r);
        return result;
    }

    std::string xadd(const std::string& key, const std::string& field, const std::string& value) {
        auto* r = cmd("XADD %s MAXLEN ~ 10000 * %s %s", key.c_str(), field.c_str(), value.c_str());
        std::string id;
        if (r && r->type == REDIS_REPLY_STRING) id.assign(r->str, r->len);
        if (r) freeReplyObject(r);
        return id;
    }

    struct StreamEntry { std::string id; std::vector<std::pair<std::string,std::string>> fields; };
    std::vector<StreamEntry> xrange(const std::string& key, const std::string& start, const std::string& end, int count = 100) {
        std::vector<StreamEntry> result;
        auto* r = cmd("XRANGE %s %s %s COUNT %d", key.c_str(), start.c_str(), end.c_str(), count);
        if (r && r->type == REDIS_REPLY_ARRAY) {
            for (size_t i = 0; i < r->elements; i++) {
                auto* entry = r->element[i];
                if (entry->type == REDIS_REPLY_ARRAY && entry->elements >= 2) {
                    StreamEntry se;
                    se.id.assign(entry->element[0]->str, entry->element[0]->len);
                    auto* flds = entry->element[1];
                    for (size_t j = 0; j+1 < flds->elements; j += 2)
                        se.fields.emplace_back(
                            std::string(flds->element[j]->str, flds->element[j]->len),
                            std::string(flds->element[j+1]->str, flds->element[j+1]->len));
                    result.push_back(std::move(se));
                }
            }
        }
        if (r) freeReplyObject(r);
        return result;
    }

    int64_t incr(const std::string& key) {
        auto* r = cmd("INCR %s", key.c_str());
        int64_t val = 0;
        if (r && r->type == REDIS_REPLY_INTEGER) val = r->integer;
        if (r) freeReplyObject(r);
        return val;
    }

    void hset(const std::string& key, const std::string& field, const std::string& value) {
        auto* r = cmd("HSET %s %s %s", key.c_str(), field.c_str(), value.c_str());
        if (r) freeReplyObject(r);
    }

    std::string hget(const std::string& key, const std::string& field) {
        auto* r = cmd("HGET %s %s", key.c_str(), field.c_str());
        std::string val;
        if (r && r->type == REDIS_REPLY_STRING) val.assign(r->str, r->len);
        if (r) freeReplyObject(r);
        return val;
    }

    void publish(const std::string& channel, const std::string& msg) {
        auto* r = cmd("PUBLISH %s %s", channel.c_str(), msg.c_str());
        if (r) freeReplyObject(r);
    }

    void flushdb() {
        auto* r = cmd("FLUSHDB");
        if (r) freeReplyObject(r);
    }

    std::vector<std::string> keys(const std::string& pattern) {
        std::vector<std::string> result;
        auto* r = cmd("KEYS %s", pattern.c_str());
        if (r && r->type == REDIS_REPLY_ARRAY)
            for (size_t i = 0; i < r->elements; i++)
                if (r->element[i]->type == REDIS_REPLY_STRING)
                    result.emplace_back(r->element[i]->str, r->element[i]->len);
        if (r) freeReplyObject(r);
        return result;
    }

    void geoadd(const std::string& key, double lon, double lat, const std::string& member) {
        auto* r = cmd("GEOADD %s %f %f %s", key.c_str(), lon, lat, member.c_str());
        if (r) freeReplyObject(r);
    }

    std::vector<std::string> geosearch(const std::string& key, double lon, double lat, double radius_m) {
        std::vector<std::string> result;
        auto* r = cmd("GEOSEARCH %s FROMLONLAT %f %f BYRADIUS %f m ASC", key.c_str(), lon, lat, radius_m);
        if (r && r->type == REDIS_REPLY_ARRAY)
            for (size_t i = 0; i < r->elements; i++)
                if (r->element[i]->type == REDIS_REPLY_STRING)
                    result.emplace_back(r->element[i]->str, r->element[i]->len);
        if (r) freeReplyObject(r);
        return result;
    }

    void zrem(const std::string& key, const std::string& member) {
        auto* r = cmd("ZREM %s %s", key.c_str(), member.c_str());
        if (r) freeReplyObject(r);
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §3  SCHEMA, PROPERTY, CHANNEL, RULE DEFINITIONS
// ════════════════════════════════════════════════════════════════════════════════

struct PropertyDef {
    std::string name; ValueType type; bool required = false;
    Value default_value; json constraints;
    bool validate(const Value& v) const {
        if (v.type != type && !v.isNil()) return false;
        if (constraints.is_null() || constraints.empty()) return true;
        if (type == ValueType::NUMBER && v.type == ValueType::NUMBER) {
            if (constraints.contains("min") && v.num_val < constraints["min"].get<double>()) return false;
            if (constraints.contains("max") && v.num_val > constraints["max"].get<double>()) return false;
        }
        return true;
    }
    json toJson() const {
        json j = {{"name",name},{"type",valueTypeName(type)},{"required",required}};
        if (!default_value.isNil()) j["default"] = default_value.toJson();
        if (!constraints.is_null()) j["constraints"] = constraints;
        return j;
    }
    static PropertyDef fromJson(const json& j) {
        PropertyDef pd; pd.name=j["name"]; pd.type=valueTypeFromString(j["type"]);
        pd.required=j.value("required",false);
        if (j.contains("default")) pd.default_value=Value::fromJson(j["default"]);
        if (j.contains("constraints")) pd.constraints=j["constraints"];
        return pd;
    }
};

enum class ChannelDirection : uint8_t { IN, OUT, BOTH };
struct ChannelDef {
    std::string name; ChannelDirection direction = ChannelDirection::IN;
    json data_schema; std::string pipeline_id;
    json toJson() const {
        return {{"name",name},{"direction",direction==ChannelDirection::IN?"in":direction==ChannelDirection::OUT?"out":"both"},
                {"data_schema",data_schema},{"pipeline_id",pipeline_id}};
    }
    static ChannelDef fromJson(const json& j) {
        ChannelDef cd; cd.name=j["name"];
        std::string d=j.value("direction","in");
        cd.direction = d=="out"?ChannelDirection::OUT : d=="both"?ChannelDirection::BOTH : ChannelDirection::IN;
        cd.data_schema=j.value("data_schema",json::object()); cd.pipeline_id=j.value("pipeline_id","");
        return cd;
    }
};

struct Rule {
    std::string id, trigger_property, condition, script;
    json toJson() const { return {{"id",id},{"trigger",trigger_property},{"condition",condition},{"script",script}}; }
    static Rule fromJson(const json& j) {
        Rule r; r.id=j["id"]; r.trigger_property=j.value("trigger","*");
        r.condition=j.value("condition",""); r.script=j.value("script",""); return r;
    }
};

struct Schema {
    std::string id, label;
    std::vector<PropertyDef> properties;
    std::vector<std::string> traits, allowed_children;
    std::vector<ChannelDef> channels;
    std::vector<Rule> rules;
    json access_policy_json;

    bool hasTrait(const std::string& t) const { for (auto& tr:traits) if(tr==t) return true; return false; }
    const PropertyDef* findProperty(const std::string& n) const { for (auto& p:properties) if(p.name==n) return &p; return nullptr; }
    const ChannelDef* findChannel(const std::string& n) const { for (auto& c:channels) if(c.name==n) return &c; return nullptr; }

    json toJson() const {
        json j={{"id",id},{"label",label},{"traits",traits},{"allowed_children",allowed_children}};
        j["properties"]=json::array(); for(auto& p:properties) j["properties"].push_back(p.toJson());
        j["channels"]=json::array(); for(auto& c:channels) j["channels"].push_back(c.toJson());
        j["rules"]=json::array(); for(auto& r:rules) j["rules"].push_back(r.toJson());
        if(!access_policy_json.is_null()) j["access_policy"]=access_policy_json;
        return j;
    }
    static Schema fromJson(const json& j) {
        Schema s; s.id=j["id"]; s.label=j.value("label",s.id);
        if(j.contains("properties")) for(auto& p:j["properties"]) s.properties.push_back(PropertyDef::fromJson(p));
        if(j.contains("traits")) s.traits=j["traits"].get<std::vector<std::string>>();
        if(j.contains("allowed_children")) s.allowed_children=j["allowed_children"].get<std::vector<std::string>>();
        if(j.contains("channels")) for(auto& c:j["channels"]) s.channels.push_back(ChannelDef::fromJson(c));
        if(j.contains("rules")) for(auto& r:j["rules"]) s.rules.push_back(Rule::fromJson(r));
        if(j.contains("access_policy")) s.access_policy_json=j["access_policy"];
        return s;
    }
};

// Utility to create schemas concisely
inline Schema makeSchema(const std::string& id, std::vector<std::pair<std::string,ValueType>> props,
                   std::vector<std::string> traits, std::vector<std::string> children = {},
                   std::vector<ChannelDef> channels = {}) {
    Schema s; s.id = id; s.label = id; s.traits = traits; s.allowed_children = children;
    s.channels = channels;
    for (auto& [name, type] : props) {
        PropertyDef pd; pd.name = name; pd.type = type;
        s.properties.push_back(pd);
    }
    return s;
}

// ════════════════════════════════════════════════════════════════════════════════
// §4  ENTITY, CHANNEL, RELATION, EVENT STRUCTS
// ════════════════════════════════════════════════════════════════════════════════

struct Channel {
    ChannelDef def; Value last_value; uint64_t last_timestamp = 0;
    std::deque<std::pair<uint64_t,Value>> history; size_t max_history = 1000;
    void push(const Value& v, uint64_t ts) {
        last_value=v; last_timestamp=ts;
        history.push_back({ts,v});
        while (history.size()>max_history) history.pop_front();
    }
};

struct Entity {
    std::string id, schema_id, parent_id, owner_principal;
    std::unordered_map<std::string,Value> properties;
    std::optional<Vec3f> position; std::optional<Quatf> orientation;
    std::optional<Vec3f> velocity; std::optional<AABB3f> bounds;
    std::unordered_map<std::string,Channel> channels;
    std::vector<std::string> children;
    uint64_t created_at=0, updated_at=0;
    std::deque<std::pair<std::string,Value>> output_queue;

    void setProperty(const std::string& k, Value v) { properties[k]=std::move(v); updated_at=now_ms(); }
    Value getProperty(const std::string& k) const { auto it=properties.find(k); return it!=properties.end()?it->second:Value::nil(); }
    bool hasProperty(const std::string& k) const { return properties.count(k)>0; }
    void pushOutput(const std::string& ch, Value v) { output_queue.push_back({ch,std::move(v)}); }

    json toJson() const {
        json j={{"id",id},{"schema_id",schema_id},{"parent_id",parent_id},
                {"owner_principal",owner_principal},{"created_at",created_at},{"updated_at",updated_at}};
        json props=json::object(); for(auto&[k,v]:properties) props[k]=v.toJson(); j["properties"]=props;
        if(position) j["position"]={position->x,position->y,position->z};
        if(orientation) j["orientation"]={orientation->w,orientation->x,orientation->y,orientation->z};
        if(velocity) j["velocity"]={velocity->x,velocity->y,velocity->z};
        if(bounds) j["bounds"]={{"min",{bounds->min.x,bounds->min.y,bounds->min.z}},{"max",{bounds->max.x,bounds->max.y,bounds->max.z}}};
        j["children"]=children;
        json ch=json::object();
        for(auto&[n,c]:channels) {
            ch[n]={{"last_timestamp",c.last_timestamp},{"history_size",c.history.size()}};
            if(!c.last_value.isNil()) ch[n]["last_value"]=c.last_value.toJson();
        }
        j["channels"]=ch; return j;
    }
};

struct Relation {
    std::string type, source_id, target_id;
    std::unordered_map<std::string,Value> properties;
    json toJson() const {
        json j={{"type",type},{"source",source_id},{"target",target_id}};
        if(!properties.empty()){json p=json::object();for(auto&[k,v]:properties)p[k]=v.toJson();j["properties"]=p;}
        return j;
    }
};

struct EventDef { std::string name, schema_id, severity; json payload_schema;
    json toJson() const { return {{"name",name},{"schema_id",schema_id},{"severity",severity},{"payload_schema",payload_schema}}; }
};
struct Event { std::string id, event_def_name, entity_id; Value payload; uint64_t timestamp;
    json toJson() const { return {{"id",id},{"event",event_def_name},{"entity_id",entity_id},{"payload",payload.toJson()},{"timestamp",timestamp}}; }
};

enum class MutationType : uint8_t {
    SET_PROPERTY, SET_POSITION, SET_VELOCITY, SET_BOUNDS,
    ADD_CHILD, REMOVE_CHILD, PUSH_CHANNEL, PUSH_OUTPUT, EMIT_EVENT
};

struct Mutation {
    MutationType type; std::string entity_id, key; Value value; uint64_t timestamp=0, sequence=0;
    json toJson() const {
        const char* n[]={"set_property","set_position","set_velocity","set_bounds","add_child","remove_child","push_channel","push_output","emit_event"};
        return {{"type",n[(int)type]},{"entity_id",entity_id},{"key",key},{"value",value.toJson()},{"timestamp",timestamp},{"sequence",sequence}};
    }
};

// Access control
enum class AccessLevel : uint8_t { NONE=0, METADATA=1, SUMMARY=2, DETAILED=3, FULL=4, ADMIN=5 };
enum class MutateScope : uint8_t { DENY=0, EPHEMERAL=1, PERSISTENT=2, STRUCTURAL=3 };

inline const char* accessLevelName(AccessLevel l) {
    switch(l){case AccessLevel::NONE:return"none";case AccessLevel::METADATA:return"metadata";case AccessLevel::SUMMARY:return"summary";
    case AccessLevel::DETAILED:return"detailed";case AccessLevel::FULL:return"full";case AccessLevel::ADMIN:return"admin";}return"none";
}
inline AccessLevel accessLevelFromString(const std::string& s) {
    if(s=="metadata")return AccessLevel::METADATA;if(s=="summary")return AccessLevel::SUMMARY;
    if(s=="detailed")return AccessLevel::DETAILED;if(s=="full")return AccessLevel::FULL;if(s=="admin")return AccessLevel::ADMIN;return AccessLevel::NONE;
}
inline const char* mutateScopeName(MutateScope s) {
    switch(s){case MutateScope::DENY:return"deny";case MutateScope::EPHEMERAL:return"ephemeral";
    case MutateScope::PERSISTENT:return"persistent";case MutateScope::STRUCTURAL:return"structural";}return"deny";
}
inline MutateScope mutateScopeFromString(const std::string& s) {
    if(s=="ephemeral")return MutateScope::EPHEMERAL;if(s=="persistent")return MutateScope::PERSISTENT;
    if(s=="structural")return MutateScope::STRUCTURAL;return MutateScope::DENY;
}

struct Principal {
    std::string id, label;
    enum class TargetType : uint8_t { ENTITY, SCHEMA, GLOBAL };
    struct Grant {
        std::string target; TargetType target_type=TargetType::GLOBAL;
        AccessLevel read_level=AccessLevel::NONE; MutateScope write_scope=MutateScope::DENY;
        uint64_t expires_at=0;
        bool isExpired() const { return expires_at>0 && now_ms()>expires_at; }
        json toJson() const {
            const char*tt[]={"entity","schema","global"};
            return {{"target",target},{"target_type",tt[(int)target_type]},{"read_level",accessLevelName(read_level)},
                    {"write_scope",mutateScopeName(write_scope)},{"expires_at",expires_at}};
        }
        static Grant fromJson(const json& j) {
            Grant g; g.target=j.value("target","*");
            std::string tt=j.value("target_type","global");
            g.target_type=tt=="entity"?TargetType::ENTITY:tt=="schema"?TargetType::SCHEMA:TargetType::GLOBAL;
            g.read_level=accessLevelFromString(j.value("read_level","none"));
            g.write_scope=mutateScopeFromString(j.value("write_scope","deny"));
            g.expires_at=j.value("expires_at",(uint64_t)0); return g;
        }
    };
    std::vector<Grant> grants;

    AccessLevel resolveReadLevel(const std::string& eid, const std::string& sid) const {
        AccessLevel best=AccessLevel::NONE;
        for(auto& g:grants){
            if(g.isExpired()) continue;
            bool m=false;
            switch(g.target_type){
                case TargetType::GLOBAL: m=(g.target=="*"); break;
                case TargetType::ENTITY: m=(g.target==eid); break;
                case TargetType::SCHEMA: m=(g.target==sid); break;
            }
            if(m && (uint8_t)g.read_level>(uint8_t)best) best=g.read_level;
        }
        return best;
    }
    MutateScope resolveWriteScope(const std::string& eid, const std::string& sid) const {
        MutateScope best=MutateScope::DENY;
        for(auto& g:grants){
            if(g.isExpired()) continue;
            bool m=false;
            switch(g.target_type){
                case TargetType::GLOBAL: m=(g.target=="*"); break;
                case TargetType::ENTITY: m=(g.target==eid); break;
                case TargetType::SCHEMA: m=(g.target==sid); break;
            }
            if(m && (uint8_t)g.write_scope>(uint8_t)best) best=g.write_scope;
        }
        return best;
    }
    json toJson() const {
        json j={{"id",id},{"label",label}}; j["grants"]=json::array();
        for(auto& g:grants) j["grants"].push_back(g.toJson()); return j;
    }
    static Principal fromJson(const json& j) {
        Principal p; p.id=j["id"]; p.label=j.value("label","");
        if(j.contains("grants")) for(auto& g:j["grants"]) p.grants.push_back(Grant::fromJson(g));
        return p;
    }
};

// Workflow structs (core data types — workflow logic in module_workflows.h)
struct WorkflowTransition {
    std::string condition, target_step_id, event_name;
    json toJson() const { json j={{"target",target_step_id}};if(!condition.empty())j["condition"]=condition;if(!event_name.empty())j["event"]=event_name;return j; }
    static WorkflowTransition fromJson(const json& j) { return {j.value("condition",""),j["target"],j.value("event","")}; }
};
struct WorkflowStep {
    std::string id, label, entry_script, exit_script;
    std::vector<WorkflowTransition> transitions;
    json toJson() const {
        json j={{"id",id},{"label",label}};if(!entry_script.empty())j["entry_script"]=entry_script;
        if(!exit_script.empty())j["exit_script"]=exit_script;
        j["transitions"]=json::array();for(auto& t:transitions)j["transitions"].push_back(t.toJson());return j;
    }
    static WorkflowStep fromJson(const json& j) {
        WorkflowStep ws;ws.id=j["id"];ws.label=j.value("label",ws.id);ws.entry_script=j.value("entry_script","");
        ws.exit_script=j.value("exit_script","");
        if(j.contains("transitions")) for(auto& t:j["transitions"]) ws.transitions.push_back(WorkflowTransition::fromJson(t));
        return ws;
    }
};
struct WorkflowDef {
    std::string id, label, initial_step_id, terminal_step_id;
    std::vector<WorkflowStep> steps;
    const WorkflowStep* findStep(const std::string& sid) const { for(auto& s:steps)if(s.id==sid)return &s;return nullptr; }
    json toJson() const {
        json j={{"id",id},{"label",label},{"initial_step",initial_step_id},{"terminal_step",terminal_step_id}};
        j["steps"]=json::array();for(auto& s:steps)j["steps"].push_back(s.toJson());return j;
    }
    static WorkflowDef fromJson(const json& j) {
        WorkflowDef wd;wd.id=j["id"];wd.label=j.value("label",wd.id);wd.initial_step_id=j["initial_step"];
        wd.terminal_step_id=j.value("terminal_step","");
        if(j.contains("steps")) for(auto& s:j["steps"]) wd.steps.push_back(WorkflowStep::fromJson(s));
        return wd;
    }
};
struct WorkflowInstance {
    std::string id, def_id, current_step_id, contract_id, status;
    std::vector<std::string> participant_ids; json state;
    uint64_t started_at=0, updated_at=0;
    json toJson() const {
        return {{"id",id},{"def_id",def_id},{"current_step",current_step_id},{"contract_id",contract_id},
                {"participant_ids",participant_ids},{"state",state},{"status",status},{"started_at",started_at},{"updated_at",updated_at}};
    }
    static WorkflowInstance fromJson(const json& j) {
        WorkflowInstance wi;wi.id=j["id"];wi.def_id=j["def_id"];wi.current_step_id=j["current_step"];
        wi.contract_id=j.value("contract_id","");wi.participant_ids=j.value("participant_ids",std::vector<std::string>{});
        wi.state=j.value("state",json::object());wi.status=j.value("status","running");
        wi.started_at=j.value("started_at",(uint64_t)0);wi.updated_at=j.value("updated_at",(uint64_t)0);return wi;
    }
};

// ── Forward declare structs from optional modules ────────────────────────────
struct AutomationRule;
struct AnalyticsScript;
struct MLModel;

// Forward declare LuaEngine and RuleEngine — defined in module_automation.h
class LuaEngine;
class RuleEngine;

// ════════════════════════════════════════════════════════════════════════════════
// §5  REDIS-BACKED WORLD GRAPH
// ════════════════════════════════════════════════════════════════════════════════

class WorldGraph {
public:
    Redis& redis;

    // Rule engine — always present as a pointer so modules can check availability
    RuleEngine* rule_engine = nullptr;

    // In-memory caches
    std::unordered_map<std::string, Schema> schema_cache;
    std::unordered_map<std::string, Entity> entity_cache;
    std::vector<Relation> relation_list;
    std::unordered_map<std::string, std::vector<size_t>> rel_by_entity;
    std::unordered_map<std::string, Principal> principals;
    std::unordered_map<std::string, WorkflowDef> workflow_defs;
    std::unordered_map<std::string, WorkflowInstance> workflow_instances;
    std::deque<Event> event_history;
    std::unordered_map<std::string, EventDef> event_defs;

    // Optional module data — stored as void* so core doesn't need module headers
    // Modules use typed accessors. These are owned by the modules.
    std::unordered_map<std::string, AnalyticsScript>* analytics_scripts = nullptr;
    std::unordered_map<std::string, MLModel>* ml_models = nullptr;

    // Indexes
    std::unordered_map<std::string, std::vector<std::string>> by_schema;
    std::unordered_map<std::string, std::vector<std::string>> by_parent;

    uint64_t next_event_id = 1;
    uint64_t mutation_seq = 1;
    std::mutex mtx;

    WorldGraph(Redis& r) : redis(r) {}

    // ── Schema ──
    bool registerSchema(const Schema& s) {
        if (schema_cache.count(s.id)) return false;
        schema_cache[s.id] = s;
        redis.set("schema:" + s.id, s.toJson().dump());
        redis.sadd("schema:_index", s.id);
        return true;
    }
    const Schema* getSchema(const std::string& id) const {
        auto it = schema_cache.find(id);
        return it != schema_cache.end() ? &it->second : nullptr;
    }
    bool updateSchema(Schema s) {
        schema_cache[s.id] = s;
        redis.set("schema:" + s.id, s.toJson().dump());
        return true;
    }

    // ── Entity ──
    Entity* createEntity(const std::string& id, const std::string& schema_id,
                         const std::string& parent_id = "",
                         const std::unordered_map<std::string, Value>& props = {},
                         const std::string& owner = "") {
        if (entity_cache.count(id)) return nullptr;
        auto* schema = getSchema(schema_id);
        if (!schema) return nullptr;

        Entity e;
        e.id = id; e.schema_id = schema_id; e.parent_id = parent_id;
        e.owner_principal = owner;
        e.created_at = now_ms(); e.updated_at = e.created_at;

        for (auto& pd : schema->properties)
            if (!pd.default_value.isNil()) e.properties[pd.name] = pd.default_value;
        for (auto& cd : schema->channels) { Channel ch; ch.def = cd; e.channels[cd.name] = std::move(ch); }
        for (auto& [k,v] : props) e.properties[k] = v;

        if (!parent_id.empty()) {
            auto pit = entity_cache.find(parent_id);
            if (pit != entity_cache.end()) pit->second.children.push_back(id);
            by_parent[parent_id].push_back(id);
        }

        by_schema[schema_id].push_back(id);
        entity_cache[id] = std::move(e);
        syncEntityToRedis(id);
        redis.sadd("entity:_index", id);
        redis.sadd("entity:_by_schema:" + schema_id, id);
        if (!parent_id.empty()) redis.sadd("entity:_by_parent:" + parent_id, id);
        if (!owner.empty()) redis.sadd("entity:_by_owner:" + owner, id);
        return &entity_cache[id];
    }

    Entity* getEntity(const std::string& id) {
        auto it = entity_cache.find(id);
        return it != entity_cache.end() ? &it->second : nullptr;
    }

    bool removeEntity(const std::string& id) {
        auto it = entity_cache.find(id);
        if (it == entity_cache.end()) return false;
        auto& e = it->second;

        if (!e.parent_id.empty()) {
            auto pit = entity_cache.find(e.parent_id);
            if (pit != entity_cache.end()) {
                auto& pc = pit->second.children;
                pc.erase(std::remove(pc.begin(), pc.end(), id), pc.end());
            }
        }

        auto children_copy = e.children;
        for (auto& cid : children_copy) removeEntity(cid);

        auto& bs = by_schema[e.schema_id];
        bs.erase(std::remove(bs.begin(), bs.end(), id), bs.end());
        if (!e.parent_id.empty()) {
            auto& bp = by_parent[e.parent_id];
            bp.erase(std::remove(bp.begin(), bp.end(), id), bp.end());
        }

        redis.del("entity:" + id);
        redis.srem("entity:_index", id);
        redis.srem("entity:_by_schema:" + e.schema_id, id);
        redis.zrem("spatial:geo", id);

        entity_cache.erase(it);
        return true;
    }

    std::vector<Entity*> queryBySchema(const std::string& sid) {
        std::vector<Entity*> result;
        auto it = by_schema.find(sid);
        if (it != by_schema.end())
            for (auto& eid : it->second)
                if (auto* e = getEntity(eid)) result.push_back(e);
        return result;
    }

    std::vector<Entity*> queryByParent(const std::string& pid) {
        std::vector<Entity*> result;
        auto it = by_parent.find(pid);
        if (it != by_parent.end())
            for (auto& eid : it->second)
                if (auto* e = getEntity(eid)) result.push_back(e);
        return result;
    }

    std::vector<Entity*> descendants(const std::string& id, const std::string& schema_filter = "") {
        std::vector<Entity*> result;
        std::queue<std::string> q; q.push(id);
        while (!q.empty()) {
            auto cur = q.front(); q.pop();
            auto* e = getEntity(cur);
            if (!e) continue;
            if (cur != id && (schema_filter.empty() || e->schema_id == schema_filter))
                result.push_back(e);
            for (auto& cid : e->children) q.push(cid);
        }
        return result;
    }

    // ── Relations ──
    void addRelation(Relation r) {
        size_t idx = relation_list.size();
        rel_by_entity[r.source_id].push_back(idx);
        rel_by_entity[r.target_id].push_back(idx);
        std::string key = "rel:" + r.source_id + ":" + r.type + ":" + r.target_id;
        redis.set(key, r.toJson().dump());
        redis.sadd("rel:_from:" + r.source_id, r.type + ":" + r.target_id);
        redis.sadd("rel:_to:" + r.target_id, r.type + ":" + r.source_id);
        relation_list.push_back(std::move(r));
    }

    std::vector<const Relation*> getRelations(const std::string& eid, const std::string& type_filter = "") const {
        std::vector<const Relation*> result;
        auto it = rel_by_entity.find(eid);
        if (it == rel_by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relation_list[idx];
            if (type_filter.empty() || r.type == type_filter) result.push_back(&r);
        }
        return result;
    }

    std::vector<std::string> getTargets(const std::string& src, const std::string& type) const {
        std::vector<std::string> result;
        auto it = rel_by_entity.find(src);
        if (it == rel_by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relation_list[idx];
            if (r.type == type && r.source_id == src) result.push_back(r.target_id);
        }
        return result;
    }

    std::vector<std::string> getSources(const std::string& tgt, const std::string& type) const {
        std::vector<std::string> result;
        auto it = rel_by_entity.find(tgt);
        if (it == rel_by_entity.end()) return result;
        for (auto idx : it->second) {
            auto& r = relation_list[idx];
            if (r.type == type && r.target_id == tgt) result.push_back(r.source_id);
        }
        return result;
    }

    bool removeRelation(const std::string& src, const std::string& tgt, const std::string& type) {
        for (size_t i = 0; i < relation_list.size(); i++) {
            auto& r = relation_list[i];
            if (r.source_id == src && r.target_id == tgt && r.type == type) {
                redis.del("rel:" + src + ":" + type + ":" + tgt);
                redis.srem("rel:_from:" + src, type + ":" + tgt);
                redis.srem("rel:_to:" + tgt, type + ":" + src);
                if (i < relation_list.size() - 1) relation_list[i] = std::move(relation_list.back());
                relation_list.pop_back();
                rebuildRelationIndex();
                return true;
            }
        }
        return false;
    }

    // ── Events ──
    void emitEvent(const std::string& name, const std::string& eid, Value payload) {
        Event ev;
        ev.id = std::to_string(next_event_id++);
        ev.event_def_name = name; ev.entity_id = eid;
        ev.payload = std::move(payload); ev.timestamp = now_ms();
        redis.xadd("events", "data", ev.toJson().dump());
        event_history.push_back(ev);
        while (event_history.size() > 10000) event_history.pop_front();
    }

    std::vector<const Event*> getEventHistory(const std::string& eid, uint64_t since = 0) const {
        std::vector<const Event*> result;
        for (auto& ev : event_history)
            if ((eid.empty() || ev.entity_id == eid) && ev.timestamp >= since)
                result.push_back(&ev);
        return result;
    }

    // ── Spatial ──
    void updateSpatialIndex(const std::string& id, double lat, double lon) {
        redis.geoadd("spatial:geo", lon, lat, id);
    }

    // ── Mutations ──
    void recordMutation(Mutation m) {
        m.timestamp = now_ms(); m.sequence = mutation_seq++;
        redis.xadd("mutations", "data", m.toJson().dump());
    }

    // ── Channel Data Push ──
    void pushChannelData(const std::string& entity_id, const std::string& channel_name, const Value& data) {
        auto* entity = getEntity(entity_id);
        if (!entity) return;
        auto ch_it = entity->channels.find(channel_name);
        if (ch_it == entity->channels.end()) return;

        ch_it->second.push(data, now_ms());
        redis.xadd("chan:" + entity_id + ":" + channel_name, "data", data.toJson().dump());

        if (data.type == ValueType::VEC3) {
            entity->position = data.vec3_val;
        } else if (data.type == ValueType::JSON_VAL && data.json_val.contains("position")) {
            auto& p = data.json_val["position"];
            if (p.is_array() && p.size() >= 3)
                entity->position = Vec3f{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
        }

        Mutation m; m.type = MutationType::PUSH_CHANNEL; m.entity_id = entity_id;
        m.key = channel_name; m.value = data;
        recordMutation(m);

        syncEntityToRedis(entity_id);
    }

    // ── Access Control ──
    bool addPrincipal(const Principal& p) {
        if (principals.count(p.id)) return false;
        principals[p.id] = p;
        redis.set("principal:" + p.id, p.toJson().dump());
        return true;
    }

    struct ResolvedAccess { AccessLevel read_level = AccessLevel::NONE; MutateScope write_scope = MutateScope::DENY; };

    ResolvedAccess resolveAccess(const std::string& pid, const std::string& eid) {
        ResolvedAccess ra;
        if (pid.empty()) { ra.read_level = AccessLevel::ADMIN; ra.write_scope = MutateScope::STRUCTURAL; return ra; }
        auto pit = principals.find(pid);
        if (pit == principals.end()) return ra;
        auto* entity = getEntity(eid);
        if (!entity) return ra;
        if (entity->owner_principal == pid) { ra.read_level = AccessLevel::FULL; ra.write_scope = MutateScope::PERSISTENT; return ra; }
        std::string cur = eid;
        while (!cur.empty()) {
            auto* e = getEntity(cur);
            if (!e) break;
            if (e->owner_principal == pid) { ra.read_level = AccessLevel::FULL; ra.write_scope = MutateScope::PERSISTENT; return ra; }
            cur = e->parent_id;
        }
        ra.read_level = pit->second.resolveReadLevel(eid, entity->schema_id);
        ra.write_scope = pit->second.resolveWriteScope(eid, entity->schema_id);
        return ra;
    }

    json filterEntityForAccess(const Entity& e, AccessLevel level) {
        if (level == AccessLevel::NONE) return json::object();
        json j = {{"id", e.id}, {"schema_id", e.schema_id}};
        if ((uint8_t)level >= (uint8_t)AccessLevel::METADATA) {
            j["parent_id"] = e.parent_id;
            if (e.position) j["position"] = {e.position->x, e.position->y, e.position->z};
        }
        if ((uint8_t)level >= (uint8_t)AccessLevel::SUMMARY) {
            json props = json::object();
            for (auto& [k,v] : e.properties) props[k] = v.toJson();
            j["properties"] = props;
        }
        if ((uint8_t)level >= (uint8_t)AccessLevel::DETAILED) {
            json ch = json::object();
            for (auto& [n,c] : e.channels) {
                ch[n] = {{"last_timestamp", c.last_timestamp}};
                if (!c.last_value.isNil()) ch[n]["last_value"] = c.last_value.toJson();
            }
            j["channels"] = ch;
            j["children"] = e.children;
            if (e.bounds) j["bounds"] = {{"min",{e.bounds->min.x,e.bounds->min.y,e.bounds->min.z}},
                                          {"max",{e.bounds->max.x,e.bounds->max.y,e.bounds->max.z}}};
        }
        return j;
    }

    json queryEntitiesFiltered(const std::string& pid, const std::string& schema_filter = "") {
        json result = json::array();
        for (auto& [eid, e] : entity_cache) {
            if (!schema_filter.empty() && e.schema_id != schema_filter) continue;
            auto access = resolveAccess(pid, eid);
            if (access.read_level == AccessLevel::NONE) continue;
            result.push_back(filterEntityForAccess(e, access.read_level));
        }
        return result;
    }

    // ── Workflows (core operations — used by workflow module) ──
    void addWorkflowDef(const WorkflowDef& def) { workflow_defs[def.id] = def; redis.set("workflow_def:" + def.id, def.toJson().dump()); }

    std::string startWorkflow(const std::string& def_id, const std::string& contract_id = "",
                               const std::vector<std::string>& participants = {}) {
        auto dit = workflow_defs.find(def_id);
        if (dit == workflow_defs.end()) return "";
        WorkflowInstance wi;
        wi.id = "wf-" + std::to_string(redis.incr("counter:workflow"));
        wi.def_id = def_id; wi.current_step_id = dit->second.initial_step_id;
        wi.contract_id = contract_id; wi.participant_ids = participants;
        wi.state = json::object(); wi.status = "running"; wi.started_at = now_ms(); wi.updated_at = wi.started_at;
        workflow_instances[wi.id] = wi;
        redis.set("workflow_inst:" + wi.id, wi.toJson().dump());
        return wi.id;
    }

    // ── Serialization ──
    json toJson() const {
        json j;
        j["schemas"] = json::object();
        for (auto& [id, s] : schema_cache) j["schemas"][id] = s.toJson();
        j["entities"] = json::object();
        for (auto& [id, e] : entity_cache) j["entities"][id] = e.toJson();
        j["relations"] = json::array();
        for (auto& r : relation_list) j["relations"].push_back(r.toJson());
        j["principals"] = json::object();
        for (auto& [id, p] : principals) j["principals"][id] = p.toJson();
        j["workflow_defs"] = json::object();
        for (auto& [id, wd] : workflow_defs) j["workflow_defs"][id] = wd.toJson();
        j["workflow_instances"] = json::object();
        for (auto& [id, wi] : workflow_instances) j["workflow_instances"][id] = wi.toJson();
        j["event_defs"] = json::object();
        for (auto& [n, d] : event_defs) j["event_defs"][n] = d.toJson();
        return j;
    }

    void syncEntityToRedis(const std::string& id) {
        auto* e = getEntity(id);
        if (e) redis.set("entity:" + id, e->toJson().dump());
    }

    // ── Schema visual metadata ──
    struct SchemaVisualMeta { std::string icon_url, model_url; };
    std::unordered_map<std::string, SchemaVisualMeta> schema_visuals;

    void setSchemaVisual(const std::string& schema_id, const std::string& icon, const std::string& model = "") {
        schema_visuals[schema_id] = {icon, model};
    }

private:
    void rebuildRelationIndex() {
        rel_by_entity.clear();
        for (size_t i = 0; i < relation_list.size(); i++) {
            rel_by_entity[relation_list[i].source_id].push_back(i);
            rel_by_entity[relation_list[i].target_id].push_back(i);
        }
    }
};
