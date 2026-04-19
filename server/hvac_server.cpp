// ════════════════════════════════════════════════════════════════════════════════
// Surds HVAC Digital Twin Server — Single File
// ════════════════════════════════════════════════════════════════════════════════
//
// Redis-backed WorldGraph engine + HVAC application.
// Entities: Building → Floor → Room → Sensors/Thermostats/Dampers
// HVAC: AC Units, Air Handlers, Ducts, Chillers
// Features: thermal simulation, owner-isolated access, spatial triggers
//
// Build:
//   g++ -std=c++17 -O2 -I../deps/crow/include -I../deps/asio/include \
//       -DASIO_STANDALONE -DCROW_USE_BOOST=0 \
//       -o hvac_server hvac_server.cpp -lpthread -lhiredis -llua -lm -ldl
//
// Requires: Redis/Valkey on localhost:6379
// Run: ./hvac_server
// Open: http://localhost:9090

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

extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}

using json = nlohmann::json;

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

const char* valueTypeName(ValueType t) {
    switch (t) {
        case ValueType::NIL: return "nil"; case ValueType::STRING: return "string";
        case ValueType::NUMBER: return "number"; case ValueType::BOOL: return "bool";
        case ValueType::VEC3: return "vec3"; case ValueType::QUAT: return "quat";
        case ValueType::JSON_VAL: return "json"; case ValueType::BLOB: return "blob";
        case ValueType::ENTITY_REF: return "entity_ref"; case ValueType::TIMESTAMP: return "timestamp";
    }
    return "unknown";
}

ValueType valueTypeFromString(const std::string& s) {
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

    // Execute command, return reply (caller must freeReplyObject)
    redisReply* cmd(const char* fmt, ...) {
        if (!ctx_) return nullptr;
        va_list ap;
        va_start(ap, fmt);
        auto* r = (redisReply*)redisvCommand(ctx_, fmt, ap);
        va_end(ap);
        return r;
    }

    // Convenience: SET key value
    bool set(const std::string& key, const std::string& val) {
        auto* r = cmd("SET %s %s", key.c_str(), val.c_str());
        bool ok = r && r->type == REDIS_REPLY_STATUS;
        if (r) freeReplyObject(r);
        return ok;
    }

    // GET → string (empty if not found)
    std::string get(const std::string& key) {
        auto* r = cmd("GET %s", key.c_str());
        std::string val;
        if (r && r->type == REDIS_REPLY_STRING) val.assign(r->str, r->len);
        if (r) freeReplyObject(r);
        return val;
    }

    // DEL
    bool del(const std::string& key) {
        auto* r = cmd("DEL %s", key.c_str());
        bool ok = r && r->type == REDIS_REPLY_INTEGER;
        if (r) freeReplyObject(r);
        return ok;
    }

    // SADD
    void sadd(const std::string& key, const std::string& member) {
        auto* r = cmd("SADD %s %s", key.c_str(), member.c_str());
        if (r) freeReplyObject(r);
    }

    // SREM
    void srem(const std::string& key, const std::string& member) {
        auto* r = cmd("SREM %s %s", key.c_str(), member.c_str());
        if (r) freeReplyObject(r);
    }

    // SMEMBERS → vector<string>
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

    // XADD to stream (field-value pairs)
    std::string xadd(const std::string& key, const std::string& field, const std::string& value) {
        auto* r = cmd("XADD %s MAXLEN ~ 10000 * %s %s", key.c_str(), field.c_str(), value.c_str());
        std::string id;
        if (r && r->type == REDIS_REPLY_STRING) id.assign(r->str, r->len);
        if (r) freeReplyObject(r);
        return id;
    }

    // XRANGE → vector of {id, fields}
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

    // INCR → int64
    int64_t incr(const std::string& key) {
        auto* r = cmd("INCR %s", key.c_str());
        int64_t val = 0;
        if (r && r->type == REDIS_REPLY_INTEGER) val = r->integer;
        if (r) freeReplyObject(r);
        return val;
    }

    // PUBLISH
    void publish(const std::string& channel, const std::string& msg) {
        auto* r = cmd("PUBLISH %s %s", channel.c_str(), msg.c_str());
        if (r) freeReplyObject(r);
    }

    // FLUSHDB (for reset)
    void flushdb() {
        auto* r = cmd("FLUSHDB");
        if (r) freeReplyObject(r);
    }

    // KEYS pattern (use sparingly)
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

    // GEOADD
    void geoadd(const std::string& key, double lon, double lat, const std::string& member) {
        auto* r = cmd("GEOADD %s %f %f %s", key.c_str(), lon, lat, member.c_str());
        if (r) freeReplyObject(r);
    }

    // GEOSEARCH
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

    // ZREM (also works for GEO since GEO is a sorted set)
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

const char* accessLevelName(AccessLevel l) {
    switch(l){case AccessLevel::NONE:return"none";case AccessLevel::METADATA:return"metadata";case AccessLevel::SUMMARY:return"summary";
    case AccessLevel::DETAILED:return"detailed";case AccessLevel::FULL:return"full";case AccessLevel::ADMIN:return"admin";}return"none";
}
AccessLevel accessLevelFromString(const std::string& s) {
    if(s=="metadata")return AccessLevel::METADATA;if(s=="summary")return AccessLevel::SUMMARY;
    if(s=="detailed")return AccessLevel::DETAILED;if(s=="full")return AccessLevel::FULL;if(s=="admin")return AccessLevel::ADMIN;return AccessLevel::NONE;
}
const char* mutateScopeName(MutateScope s) {
    switch(s){case MutateScope::DENY:return"deny";case MutateScope::EPHEMERAL:return"ephemeral";
    case MutateScope::PERSISTENT:return"persistent";case MutateScope::STRUCTURAL:return"structural";}return"deny";
}
MutateScope mutateScopeFromString(const std::string& s) {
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

// Workflow structs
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

// ════════════════════════════════════════════════════════════════════════════════
// §4b  LUA-POWERED AUTOMATION RULE ENGINE
// ════════════════════════════════════════════════════════════════════════════════
// Rules: trigger (schema + property) → condition (Lua expr) → script (Lua code).
// Lua sandbox provides: set_property, get_property, emit_event, get_children,
//   get_parent, get_related, now_ms, math.clamp.
// AutomationRule wraps Rule with metadata for the UI (name, category, history).

// Forward declaration
class WorldGraph;

struct AutomationRule {
    std::string id;
    std::string name;
    std::string description;
    bool enabled = true;

    // Trigger: which entities + what property change activates this rule
    struct Trigger {
        std::string type;       // "property_change", "threshold", "periodic", "event"
        std::string schema_id;  // match entities of this schema (required)
        std::string property;   // property to watch, or "*" for any
        std::string event_name; // for event triggers
        json toJson() const { return {{"type",type},{"schema_id",schema_id},{"property",property},{"event_name",event_name}}; }
        static Trigger fromJson(const json& j) {
            return {j.value("type","property_change"),j.value("schema_id",""),j.value("property","*"),j.value("event_name","")};
        }
    } trigger;

    // Lua condition expression (returns bool). Empty = always true.
    // Available: entity.id, entity.schema, entity.props.*, entity.parent_id
    std::string condition;

    // Lua script body. Available functions:
    //   set_property(entity_id, key, value)
    //   get_property(entity_id, key) → value
    //   emit_event(name, entity_id, payload_str)
    //   get_children(entity_id, schema_filter) → table of {id, schema_id}
    //   get_parent(entity_id) → parent_id
    //   get_related(entity_id, relation_type) → table of target IDs
    //   now_ms() → current epoch ms
    //   math.max, math.min, math.abs
    std::string script;

    std::string category;       // "thermal","lighting","ventilation","safety","maintenance"
    uint64_t last_fired_ms = 0;
    uint64_t fire_count = 0;
    uint64_t cooldown_ms = 0;   // min ms between firings (per-rule, not per-entity)

    // Execution history ring buffer
    struct FiringRecord {
        uint64_t timestamp;
        std::string entity_id;
        std::string entity_label;
        std::vector<std::string> actions_taken;
    };
    std::deque<FiringRecord> history; // last 50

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

// ── Lua Engine ──
// Embedded Lua 5.4 for rule condition evaluation and script execution.
// Provides sandboxed access to WorldGraph entities.

class LuaEngine {
    lua_State* L = nullptr;
    bool available_ = false;

public:
    // Results collected during script execution
    struct ScriptResult {
        bool success = false;
        std::string error;
        // Mutations: {entity_id, property, value}
        struct PropSet { std::string entity_id, key; Value value; };
        std::vector<PropSet> property_sets;
        // Events: {name, entity_id, payload}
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

    // Build Lua environment string from entity properties
    static std::string buildEntityEnv(const Entity& entity) {
        std::string s = "entity = { id = \"" + entity.id + "\", schema = \"" + entity.schema_id
                      + "\", parent_id = \"" + entity.parent_id + "\", props = {} }\n";
        for (auto& [k, v] : entity.properties) {
            if (v.type == ValueType::NUMBER)
                s += "entity.props." + k + " = " + std::to_string(v.num_val) + "\n";
            else if (v.type == ValueType::BOOL)
                s += "entity.props." + k + " = " + (v.bool_val ? "true" : "false") + "\n";
            else if (v.type == ValueType::STRING) {
                // Escape quotes in string values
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

    // Evaluate a condition expression. Returns true if condition passes.
    bool evaluateCondition(const std::string& expr, const Entity& entity) {
        if (!available_ || expr.empty()) return true;
        std::string code = buildEntityEnv(entity) + "return " + expr;
        if (luaL_dostring(L, code.c_str()) == LUA_OK) {
            bool result = lua_toboolean(L, -1);
            lua_pop(L, 1);
            return result;
        }
        lua_pop(L, 1);
        return false; // error → don't fire
    }

    // Execute a rule script. Collects property mutations and events via C callbacks.
    // wg_ptr is passed as lightuserdata for get_property, get_children, etc.
    ScriptResult executeScript(const std::string& script, const Entity& entity, void* wg_ptr) {
        ScriptResult result;
        if (!available_ || script.empty()) { result.success = true; return result; }

        // Stash pointers for callbacks
        lua_pushlightuserdata(L, &result);
        lua_setglobal(L, "_result_ptr");
        lua_pushlightuserdata(L, wg_ptr);
        lua_setglobal(L, "_wg_ptr");

        // Register C callbacks
        registerSetProperty(L);
        registerEmitEvent(L);
        registerGetProperty(L);
        registerGetChildren(L);
        registerGetParent(L);
        registerGetRelated(L);
        registerNowMs(L);
        registerClamp(L);
        registerSshExec(L);

        // Build and execute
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

private:
    // These are implemented after WorldGraph is defined (they need entity_cache access)
    static void registerSetProperty(lua_State* L);
    static void registerEmitEvent(lua_State* L);
    static void registerGetProperty(lua_State* L);
    static void registerGetChildren(lua_State* L);
    static void registerGetParent(lua_State* L);
    static void registerGetRelated(lua_State* L);
    static void registerNowMs(lua_State* L);
    static void registerClamp(lua_State* L);
    static void registerSshExec(lua_State* L);
};

// ── Rule Engine ──
// Manages AutomationRules, evaluates triggers, runs Lua conditions/scripts.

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

    // Main evaluation: find matching rules for entity + trigger, evaluate condition, run script
    // Called from simulation tick after property changes.
    void evaluateRules(const std::string& entity_id, const std::string& trigger_type,
                       const std::string& trigger_property, WorldGraph& wg);

    // Evaluate all periodic rules (called once per tick for schema-wide periodic triggers)
    void evaluatePeriodicRules(WorldGraph& wg);

    json toJson() const {
        json j = json::array();
        for (auto& r : rules) j.push_back(r.toJson());
        return j;
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §4c  ANALYTICS SCRIPTS & ML MODEL REGISTRY
// ════════════════════════════════════════════════════════════════════════════════
// Analytics Scripts: run Lua analysis on entity data (anomaly detection, trends).
// ML Models: registered external model endpoints for inference.

struct AnalyticsScript {
    std::string id;
    std::string name;
    std::string description;
    bool enabled = true;
    std::string schedule;       // "on_demand", "every_tick", "every_5s", "every_30s", "every_60s"
    std::string target_schema;  // which entities to analyze (or "" for all)
    std::string script;         // Lua code. Extra functions: log_result(key, value), get_history(entity_id, prop, count)

    // Results
    struct Result {
        uint64_t timestamp;
        std::string entity_id;
        json data;  // { key: value, ... }
    };
    std::deque<Result> results; // last 200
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

struct MLModel {
    std::string id;
    std::string name;
    std::string description;
    std::string model_type;     // "anomaly_detection", "prediction", "classification", "regression"
    std::string endpoint;       // HTTP endpoint for external model, or "builtin:<name>"
    bool enabled = true;

    // Input/output spec
    struct IOSpec {
        std::string entity_schema;      // target entity schema
        std::vector<std::string> input_properties;  // properties to feed as input
        std::string output_property;    // where to store result
        std::string trigger;            // "on_change", "periodic", "on_demand"
        uint64_t interval_ms = 60000;   // for periodic trigger
    } io;

    // Stats
    uint64_t last_inference_ms = 0;
    uint64_t inference_count = 0;
    double last_latency_ms = 0;
    std::string last_error;

    // Results history
    struct InferenceResult {
        uint64_t timestamp;
        std::string entity_id;
        json input;
        json output;
        double latency_ms;
    };
    std::deque<InferenceResult> history; // last 100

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

// ════════════════════════════════════════════════════════════════════════════════
// §5  REDIS-BACKED WORLD GRAPH
// ════════════════════════════════════════════════════════════════════════════════
// Same API as world_model.cpp WorldGraph, backed by Redis.
// Uses in-memory caches for hot-path performance + Redis for durability.

class WorldGraph {
public:
    Redis& redis;
    RuleEngine rule_engine;

    // In-memory caches (rebuilt from Redis on startup, kept in sync)
    std::unordered_map<std::string, Schema> schema_cache;
    std::unordered_map<std::string, Entity> entity_cache;
    std::vector<Relation> relation_list;
    std::unordered_map<std::string, std::vector<size_t>> rel_by_entity;
    std::unordered_map<std::string, Principal> principals;
    std::unordered_map<std::string, WorkflowDef> workflow_defs;
    std::unordered_map<std::string, WorkflowInstance> workflow_instances;
    std::deque<Event> event_history;
    std::unordered_map<std::string, EventDef> event_defs;
    std::unordered_map<std::string, AnalyticsScript> analytics_scripts;
    std::unordered_map<std::string, MLModel> ml_models;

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

        // Remove from parent
        if (!e.parent_id.empty()) {
            auto pit = entity_cache.find(e.parent_id);
            if (pit != entity_cache.end()) {
                auto& pc = pit->second.children;
                pc.erase(std::remove(pc.begin(), pc.end(), id), pc.end());
            }
        }

        // Remove children recursively
        auto children_copy = e.children;
        for (auto& cid : children_copy) removeEntity(cid);

        // Clean indexes
        auto& bs = by_schema[e.schema_id];
        bs.erase(std::remove(bs.begin(), bs.end(), id), bs.end());
        if (!e.parent_id.empty()) {
            auto& bp = by_parent[e.parent_id];
            bp.erase(std::remove(bp.begin(), bp.end(), id), bp.end());
        }

        // Remove from Redis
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
                // Swap-remove
                if (i < relation_list.size() - 1) relation_list[i] = std::move(relation_list.back());
                relation_list.pop_back();
                // Rebuild rel_by_entity (simple approach)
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

        // Position update
        if (data.type == ValueType::VEC3) {
            entity->position = data.vec3_val;
        } else if (data.type == ValueType::JSON_VAL && data.json_val.contains("position")) {
            auto& p = data.json_val["position"];
            if (p.is_array() && p.size() >= 3)
                entity->position = Vec3f{p[0].get<float>(), p[1].get<float>(), p[2].get<float>()};
        }

        // Record mutation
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
        // Check ancestry: if any ancestor is owned by this principal, grant access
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

    // ── Workflows ──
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

    // Advance running workflow instances — evaluate transitions, move to next step
    void advanceWorkflows() {
        for (auto& [wid, wi] : workflow_instances) {
            if (wi.status != "running") continue;
            auto dit = workflow_defs.find(wi.def_id);
            if (dit == workflow_defs.end()) continue;
            auto* step = dit->second.findStep(wi.current_step_id);
            if (!step) continue;
            for (auto& tr : step->transitions) {
                bool should_transition = false;
                if (tr.condition.empty()) {
                    should_transition = true;
                } else {
                    // Evaluate condition as Lua expression with workflow state
                    std::string lua_code = "state = {}\n";
                    if (wi.state.is_object()) {
                        for (auto& [k, v] : wi.state.items()) {
                            if (v.is_number()) lua_code += "state." + k + " = " + std::to_string(v.get<double>()) + "\n";
                            else if (v.is_boolean()) lua_code += "state." + k + " = " + (v.get<bool>() ? "true" : "false") + "\n";
                            else if (v.is_string()) lua_code += "state." + k + " = \"" + v.get<std::string>() + "\"\n";
                        }
                    }
                    lua_code += "return " + tr.condition;
                    lua_State* L = rule_engine.lua.getState();
                    if (L && luaL_dostring(L, lua_code.c_str()) == LUA_OK) {
                        should_transition = lua_toboolean(L, -1);
                        lua_pop(L, 1);
                    } else if (L) { lua_pop(L, 1); }
                }
                if (should_transition) {
                    // Execute exit script
                    if (!step->exit_script.empty() && rule_engine.lua.getState()) {
                        luaL_dostring(rule_engine.lua.getState(), step->exit_script.c_str());
                        lua_settop(rule_engine.lua.getState(), 0);
                    }
                    wi.current_step_id = tr.target_step_id;
                    wi.updated_at = now_ms();
                    // Check terminal
                    if (wi.current_step_id == dit->second.terminal_step_id) wi.status = "completed";
                    // Execute entry script of new step
                    auto* newStep = dit->second.findStep(wi.current_step_id);
                    if (newStep && !newStep->entry_script.empty() && rule_engine.lua.getState()) {
                        luaL_dostring(rule_engine.lua.getState(), newStep->entry_script.c_str());
                        lua_settop(rule_engine.lua.getState(), 0);
                    }
                    // Emit transition event
                    emitEvent("workflow_transition", wid,
                        Value::jsonVal(json({{"from",step->id},{"to",tr.target_step_id},{"workflow",wid}})));
                    redis.set("workflow_inst:" + wi.id, wi.toJson().dump());
                    break; // one transition per tick
                }
            }
        }
    }

    // ── Analytics Scripts ──
    void runAnalyticsScript(const std::string& script_id) {
        auto it = analytics_scripts.find(script_id);
        if (it == analytics_scripts.end() || !it->second.enabled) return;
        auto& script = it->second;
        lua_State* L = rule_engine.lua.getState();
        if (!L) { script.last_error = "Lua not available"; return; }

        // Collect target entities
        std::vector<std::string> target_ids;
        if (script.target_schema.empty()) {
            for (auto& [eid, _] : entity_cache) target_ids.push_back(eid);
        } else {
            auto sit = by_schema.find(script.target_schema);
            if (sit != by_schema.end()) target_ids = sit->second;
        }

        // Build Lua environment with result collection
        json collected_results = json::object();
        // Register log_result callback
        lua_pushlightuserdata(L, &collected_results);
        lua_setglobal(L, "_analytics_results");
        lua_pushcfunction(L, [](lua_State* LS) -> int {
            lua_getglobal(LS, "_analytics_results");
            auto* results = static_cast<json*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);
            std::string key = luaL_checkstring(LS, 1);
            // Recursive Lua→json converter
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

        // Register WorldGraph pointer
        lua_pushlightuserdata(L, this);
        lua_setglobal(L, "_wg_ptr");

        // Run for each entity
        for (auto& eid : target_ids) {
            auto eit = entity_cache.find(eid);
            if (eit == entity_cache.end()) continue;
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
    }

    void runPeriodicAnalytics() {
        uint64_t now = now_ms();
        for (auto& [id, script] : analytics_scripts) {
            if (!script.enabled || script.schedule == "on_demand") continue;
            uint64_t interval = 0;
            if (script.schedule == "every_tick") interval = 0;
            else if (script.schedule == "every_5s") interval = 5000;
            else if (script.schedule == "every_30s") interval = 30000;
            else if (script.schedule == "every_60s") interval = 60000;
            else continue;
            if (interval > 0 && script.last_run_ms > 0 && (now - script.last_run_ms) < interval) continue;
            runAnalyticsScript(id);
        }
    }

    // ── ML Model Inference ──
    json runMLInference(const std::string& model_id, const std::string& entity_id) {
        auto mit = ml_models.find(model_id);
        if (mit == ml_models.end() || !mit->second.enabled) return {{"error","model not found or disabled"}};
        auto& model = mit->second;
        auto eit = entity_cache.find(entity_id);
        if (eit == entity_cache.end()) return {{"error","entity not found"}};

        // Build input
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
            // Built-in models
            std::string builtin = model.endpoint.substr(8);
            if (builtin == "anomaly_zscore") {
                // Simple Z-score anomaly detection on first input property
                if (!model.io.input_properties.empty()) {
                    std::string prop = model.io.input_properties[0];
                    double val = input.value(prop, 0.0);
                    // Compute mean/std from recent history in analytics results
                    double mean = val, std_dev = 1.0;
                    // Simplified: use entity's own value vs schema average
                    auto sit = by_schema.find(eit->second.schema_id);
                    if (sit != by_schema.end() && sit->second.size() > 1) {
                        double sum = 0, sq_sum = 0; int cnt = 0;
                        for (auto& sid : sit->second) {
                            auto se = entity_cache.find(sid);
                            if (se == entity_cache.end()) continue;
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
                // Simple linear trend from event history
                output = {{"trend","stable"},{"slope",0.0}};
            } else if (builtin == "threshold_predictor") {
                // Predict when a value will cross a threshold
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
            // External HTTP endpoint — POST input, get output
            // For now, return a placeholder (real impl would use libcurl)
            output = {{"error","external endpoints require libcurl"},{"endpoint",model.endpoint},{"input",input}};
        } else {
            output = {{"error","no endpoint configured"}};
        }

        double latency = (double)(now_ms() - start);
        model.last_inference_ms = now_ms();
        model.inference_count++;
        model.last_latency_ms = latency;

        // Store result
        MLModel::InferenceResult ir;
        ir.timestamp = now_ms(); ir.entity_id = entity_id; ir.input = input; ir.output = output; ir.latency_ms = latency;
        model.history.push_back(ir);
        if (model.history.size() > 100) model.history.pop_front();

        // Write output to entity property if configured
        if (!model.io.output_property.empty() && !output.contains("error")) {
            auto* target = getEntity(entity_id);
            if (target) {
                target->setProperty(model.io.output_property, Value::jsonVal(output));
                syncEntityToRedis(entity_id);
            }
        }

        return output;
    }

    void runPeriodicMLModels() {
        uint64_t now = now_ms();
        for (auto& [id, model] : ml_models) {
            if (!model.enabled || model.io.trigger != "periodic") continue;
            if (model.last_inference_ms > 0 && (now - model.last_inference_ms) < model.io.interval_ms) continue;
            auto sit = by_schema.find(model.io.entity_schema);
            if (sit == by_schema.end()) continue;
            for (auto& eid : sit->second) runMLInference(id, eid);
        }
    }

    // ── Serialization (full state dump for /state) ──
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

private:
    void rebuildRelationIndex() {
        rel_by_entity.clear();
        for (size_t i = 0; i < relation_list.size(); i++) {
            rel_by_entity[relation_list[i].source_id].push_back(i);
            rel_by_entity[relation_list[i].target_id].push_back(i);
        }
    }
};

// ════════════════════════════════════════════════════════════════════════════════
// §5b MOVEMENT TRACKING & DWELL TIME ANALYTICS
// ════════════════════════════════════════════════════════════════════════════════

struct MovementPoint {
    float x, y;          // world coords (meters)
    uint64_t timestamp;  // ms
    std::string room_id; // which room the point fell in (empty if outside)
    int occupant_id = 0; // which person this belongs to
};

struct DwellRecord {
    std::string room_id;
    uint64_t enter_ms = 0, exit_ms = 0; // 0 exit = still present
    float avg_x = 0, avg_y = 0;
};

// Per-room analytics: movement trail, heatmap grid, dwell stats
class MovementAnalytics {
public:
    // Ring buffer of recent movement detections (all rooms combined)
    std::deque<MovementPoint> trail;          // last N points
    size_t max_trail = 10000;

    // Heatmap: per-room grid cells (room_id → 2D grid of visit counts)
    struct RoomGrid {
        std::string room_id;
        float origin_x, origin_y, width, height;
        int cols, rows;
        float cell_size;               // meters per cell
        std::vector<int> cells;        // row-major hit counts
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

    // Dwell time tracking: per-person (we'll simulate as anonymous detections)
    // Simplified: track current dwell per room (last detection time per room)
    struct RoomDwell {
        uint64_t first_detection_ms = 0;
        uint64_t last_detection_ms = 0;
        int total_detections = 0;
        float total_dwell_seconds = 0;   // cumulative
        int visit_count = 0;             // number of distinct visits
        float avg_dwell_seconds = 0;
    };
    std::unordered_map<std::string, RoomDwell> dwell_stats;

    // Initialize room grids from entity bounds
    void initRoomGrid(const std::string& room_id, float x0, float y0, float x1, float y1) {
        RoomGrid g;
        g.room_id = room_id;
        g.init(x0, y0, x1 - x0, y1 - y0, 0.5f);
        room_grids[room_id] = std::move(g);
    }

    // Record dwell for a room (called by OccupantSimulation)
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

    // Find which room contains point (x, y) using entity bounds
    std::string findRoomAt(float x, float y, WorldGraph& wg) {
        for (auto& [id, e] : wg.entity_cache) {
            if (e.schema_id != "room" || !e.bounds) continue;
            if (x >= e.bounds->min.x && x <= e.bounds->max.x &&
                y >= e.bounds->min.z && y <= e.bounds->max.z) return id;
        }
        return "";
    }

    // Get trail as JSON (last N points)
    json trailJson(int limit = 500) const {
        json arr = json::array();
        int start = std::max(0, (int)trail.size() - limit);
        for (int i = start; i < (int)trail.size(); i++) {
            auto& p = trail[i];
            arr.push_back({{"x", p.x}, {"y", p.y}, {"ts", p.timestamp}, {"room", p.room_id}, {"oid", p.occupant_id}});
        }
        return arr;
    }

    // Get dwell stats as JSON
    json dwellJson() const {
        json obj = json::object();
        for (auto& [rid, d] : dwell_stats) {
            // Finalize current visit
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

    // Get all room heatmap grids as JSON
    json heatmapGridsJson() const {
        json arr = json::array();
        for (auto& [id, g] : room_grids) arr.push_back(g.toJson());
        return arr;
    }
};

// Persistent occupant walker — smooth waypoint-based movement within rooms
struct OccupantWalker {
    int id;
    std::string room_id;
    float x, y;           // current position (world coords)
    float target_x, target_y; // current waypoint
    float speed;           // meters per game-second
    bool active = false;

    void init(int _id, const std::string& rid, float x0, float y0, float x1, float y1) {
        id = _id; room_id = rid; active = true;
        speed = 0.3f + (rand() % 100) / 200.0f; // 0.3-0.8 m/s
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
// §5b  LUA ENGINE CALLBACKS + RULE ENGINE EVALUATION (needs WorldGraph)
// ════════════════════════════════════════════════════════════════════════════════

// Static C functions for Lua callbacks (can't use lambdas with lua_pushcfunction in Lua 5.4)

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

// SSH execution log (thread-safe)
struct SshExecRecord {
    uint64_t timestamp;
    std::string host, user, command;
    int exit_code;
    std::string output;
    std::string triggered_by; // rule id or entity id
};
static std::mutex ssh_log_mtx;
static std::deque<SshExecRecord> ssh_log;
static const size_t SSH_LOG_MAX = 100;

static int lua_cb_ssh_exec(lua_State* LS) {
    std::string host = luaL_checkstring(LS, 1);
    std::string user = lua_isstring(LS, 2) ? lua_tostring(LS, 2) : "root";
    std::string command = luaL_checkstring(LS, 3);

    // Record in the result for logging
    lua_getglobal(LS, "_result_ptr");
    auto* res = static_cast<LuaEngine::ScriptResult*>(lua_touserdata(LS, -1)); lua_pop(LS, 1);

    // Execute SSH command asynchronously (fire-and-forget with logging)
    std::string ssh_cmd = "ssh -o ConnectTimeout=5 -o StrictHostKeyChecking=no "
                          + user + "@" + host + " '" + command + "' 2>&1";

    // Log the attempt
    SshExecRecord rec;
    rec.timestamp = now_ms();
    rec.host = host; rec.user = user; rec.command = command;
    rec.triggered_by = "lua_script";

    // Run in a detached thread to avoid blocking the simulation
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
        rec_copy->output = output.substr(0, 1000); // cap output
        rec_copy->exit_code = exit_code;

        std::lock_guard<std::mutex> lock(ssh_log_mtx);
        ssh_log.push_back(*rec_copy);
        while (ssh_log.size() > SSH_LOG_MAX) ssh_log.pop_front();
    }).detach();

    // Also emit as event so it shows in automation history
    LuaEngine::ScriptResult::EventEmit ev;
    ev.name = "ssh_exec";
    ev.entity_id = "";
    ev.payload = "{\"host\":\"" + host + "\",\"user\":\"" + user +
                 "\",\"command\":\"" + command + "\"}";
    res->events.push_back(ev);

    lua_pushboolean(LS, 1); // return true
    return 1;
}

// Register functions — just set globals using the static C functions above
void LuaEngine::registerSetProperty(lua_State* L) {
    lua_pushcfunction(L, lua_cb_set_property);
    lua_setglobal(L, "set_property");
}
void LuaEngine::registerEmitEvent(lua_State* L) {
    lua_pushcfunction(L, lua_cb_emit_event);
    lua_setglobal(L, "emit_event");
}
void LuaEngine::registerGetProperty(lua_State* L) {
    lua_pushcfunction(L, lua_cb_get_property);
    lua_setglobal(L, "get_property");
}
void LuaEngine::registerGetChildren(lua_State* L) {
    lua_pushcfunction(L, lua_cb_get_children);
    lua_setglobal(L, "get_children");
}
void LuaEngine::registerGetParent(lua_State* L) {
    lua_pushcfunction(L, lua_cb_get_parent);
    lua_setglobal(L, "get_parent");
}
void LuaEngine::registerGetRelated(lua_State* L) {
    lua_pushcfunction(L, lua_cb_get_related);
    lua_setglobal(L, "get_related");
}
void LuaEngine::registerNowMs(lua_State* L) {
    lua_pushcfunction(L, lua_cb_now_ms);
    lua_setglobal(L, "now_ms");
}
void LuaEngine::registerClamp(lua_State* L) {
    lua_pushcfunction(L, lua_cb_clamp);
    lua_setglobal(L, "clamp");
}
void LuaEngine::registerSshExec(lua_State* L) {
    lua_pushcfunction(L, lua_cb_ssh_exec);
    lua_setglobal(L, "ssh_exec");
}

// ── RuleEngine::evaluateRules ──
// For a specific entity + trigger, find all matching rules and execute them.
void RuleEngine::evaluateRules(const std::string& entity_id, const std::string& trigger_type,
                               const std::string& trigger_property, WorldGraph& wg) {
    auto eit = wg.entity_cache.find(entity_id);
    if (eit == wg.entity_cache.end()) return;
    auto& entity = eit->second;
    uint64_t now = now_ms();

    for (auto& rule : rules) {
        if (!rule.enabled) continue;

        // Check trigger match
        if (rule.trigger.type != trigger_type && rule.trigger.type != "any") continue;
        if (!rule.trigger.schema_id.empty() && rule.trigger.schema_id != entity.schema_id) continue;
        if (rule.trigger.property != "*" && !rule.trigger.property.empty()
            && rule.trigger.property != trigger_property) continue;

        // Check cooldown
        if (rule.cooldown_ms > 0 && rule.last_fired_ms > 0
            && (now - rule.last_fired_ms) < rule.cooldown_ms) continue;

        // Evaluate Lua condition
        if (!lua.evaluateCondition(rule.condition, entity)) continue;

        // Execute Lua script
        auto result = lua.executeScript(rule.script, entity, &wg);

        if (result.success) {
            // Apply property mutations
            std::vector<std::string> action_descs;
            for (auto& ps : result.property_sets) {
                auto* target = wg.getEntity(ps.entity_id);
                if (target) {
                    target->setProperty(ps.key, ps.value);
                    wg.syncEntityToRedis(ps.entity_id);
                    action_descs.push_back("set " + ps.entity_id + "." + ps.key);
                }
            }

            // Emit events
            for (auto& ev : result.events) {
                std::string ev_eid = ev.entity_id.empty() ? entity_id : ev.entity_id;
                wg.emitEvent(ev.name, ev_eid, ev.payload.empty() ? Value::nil() :
                    Value::jsonVal(json::parse(ev.payload, nullptr, false)));
                action_descs.push_back("emit " + ev.name);
            }

            // Record firing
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

// ── RuleEngine::evaluatePeriodicRules ──
// For periodic triggers: iterate all entities of the matching schema and evaluate.
void RuleEngine::evaluatePeriodicRules(WorldGraph& wg) {
    for (auto& rule : rules) {
        if (!rule.enabled || rule.trigger.type != "periodic") continue;
        if (rule.trigger.schema_id.empty()) continue;

        auto sit = wg.by_schema.find(rule.trigger.schema_id);
        if (sit == wg.by_schema.end()) continue;

        // Copy IDs to avoid iterator invalidation
        auto ids = sit->second;
        for (auto& eid : ids) {
            auto eit = wg.entity_cache.find(eid);
            if (eit == wg.entity_cache.end()) continue;
            auto& entity = eit->second;

            // Per-entity cooldown check (use rule-level, not per-entity, for simplicity)
            uint64_t now = now_ms();

            // Evaluate condition
            if (!lua.evaluateCondition(rule.condition, entity)) continue;

            // Execute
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

// ════════════════════════════════════════════════════════════════════════════════
// §6  HVAC SCHEMA REGISTRATION
// ════════════════════════════════════════════════════════════════════════════════

Schema makeSchema(const std::string& id, std::vector<std::pair<std::string,ValueType>> props,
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

void registerHVACSchemas(WorldGraph& wg) {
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

    // Datacenter schemas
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

    // ── BMS Ingress Schemas ──────────────────────────────────────────────────
    // These schemas are populated by the Python ingress drivers (BACnet, Modbus,
    // IEC 61850, M-Bus) pushing data via the REST API.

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
}

// ════════════════════════════════════════════════════════════════════════════════
// §7  HVAC DEMO SCENE — "SURDS TOWER"
// ════════════════════════════════════════════════════════════════════════════════

void setupHVACDemo(WorldGraph& wg) {
    double bldg_lat = 40.7128, bldg_lon = -74.0060; // NYC
    auto N = [](double v) { return Value::number(v); };
    auto S = [](const std::string& s) { return Value::string(s); };

    // Building
    auto* bldg = wg.createEntity("bldg-surds-tower", "building", "", {
        {"name", S("Surds Tower")}, {"address", S("100 Digital Twin Ave, NYC")},
        {"floors_count", N(3)}, {"lat", N(bldg_lat)}, {"lon", N(bldg_lon)}, {"gross_area_sqm", N(4500)}
    }, "surds-corp");
    if (bldg) { bldg->position = Vec3f{(float)bldg_lat, (float)bldg_lon, 0}; bldg->bounds = AABB3f{{-30,-20,0},{30,20,12}}; }
    wg.updateSpatialIndex("bldg-surds-tower", bldg_lat, bldg_lon);

    // Floor definitions: {id, level, label, rooms:[{id, name, type, area, x_off, y_off, w, d}]}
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

        // Air handler per floor
        std::string ahu_id = "ahu-" + fs.id;
        wg.createEntity(ahu_id, "air_handler", fs.id, {
            {"fan_speed_pct", N(60)}, {"filter_status", S("clean")}, {"coil_temp_c", N(12)},
            {"cfm_output", N(2000)}, {"design_cfm", N(3000)}, {"status", S("running")},
            {"supply_temp_c", N(14)}, {"return_temp_c", N(24)}
        }, "surds-corp");

        // Supply + return ducts per floor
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
            float base_temp = rs.target_temp + ((rand() % 40) - 20) / 10.0f; // within ±2°C of target
            float base_humidity = 45.0f + ((rand() % 20) - 10) / 5.0f; // 43-47%
            float base_co2 = 420.0f + (rand() % 80); // 420-500 ppm (realistic indoor baseline)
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

            // Duct serves room
            wg.addRelation({"serves", "duct-supply-" + fs.id, rs.id, {}});
            wg.addRelation({"returns_to", rs.id, "duct-return-" + fs.id, {}});

            // Sensors: temp, humidity, co2, occupancy — readings match room state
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

            // Motion sensor (tracks x,y coordinates of movement)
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

            // Light (auto-controlled by motion sensor)
            wg.createEntity(light_id, "light", rs.id, {
                {"label", S(rs.name + " Light")}, {"status", S("off")}, {"brightness_pct", N(0)},
                {"auto_mode", S("motion")}, {"triggered_by", S(motion_id)},
                {"on_since_ms", N(0)}, {"off_delay_s", N(300)}, {"power_w", N(60)}
            }, "surds-corp");
            auto* le = wg.getEntity(light_id);
            if (le) le->position = Vec3f{rs.x + rs.w / 2.0f, 2.9f, rs.y + rs.d / 2.0f};
            wg.addRelation({"controls", motion_id, light_id, {}});

            // Thermostat
            std::string tstat_id = "tstat-" + rs.id;
            wg.createEntity(tstat_id, "thermostat", rs.id, {
                {"setpoint_c", N(rs.target_temp)}, {"mode", S("auto")}, {"hysteresis", N(0.5)},
                {"occupied_setpoint_c", N(rs.target_temp)}, {"unoccupied_setpoint_c", N(rs.target_temp + 3)}
            }, "surds-corp");

            // VAV damper
            std::string damp_id = "damper-" + rs.id;
            wg.createEntity(damp_id, "damper", rs.id, {
                {"position_pct", N(50)}, {"damper_type", S("VAV")},
                {"linked_duct_id", S("duct-supply-" + fs.id)}, {"status", S("normal")}
            }, "surds-corp");
            wg.addRelation({"controls", tstat_id, damp_id, {}});
        }
    }

    // AC Units (rooftop)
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

    // Chiller
    wg.createEntity("chiller-1", "chiller", "bldg-surds-tower", {
        {"capacity_tons", N(100)}, {"cop", N(4.2)}, {"supply_temp_c", N(7)},
        {"return_temp_c", N(12)}, {"power_kw", N(85)}, {"status", S("running")}
    }, "surds-corp");

    // Relations: AC units feed air handlers
    for (auto& fs : floors) {
        wg.addRelation({"feeds_into", "ac-unit-1", "ahu-" + fs.id, {}});
    }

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
    // Grant specific access to floor-2 entities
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

    // ══════════════════════════════════════════════════════════════════════
    // DATACENTER — Basement floor with server racks and CPU nodes
    // ══════════════════════════════════════════════════════════════════════
    {
        float dc_z = -4.0f; // basement level
        wg.createEntity("floor-dc", "floor", "bldg-surds-tower", {
            {"level", N(0)}, {"label", S("Datacenter (B1)")}, {"height_m", N(4)}, {"area_sqm", N(800)}
        }, "surds-corp");
        auto* dcf = wg.getEntity("floor-dc");
        if (dcf) dcf->bounds = AABB3f{{-25, -15, dc_z}, {25, 15, dc_z + 4}};

        // Server room on this floor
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
            float inlet = 18 + (rk.power / 7200.0f) * 6; // 18-24°C based on load
            float exhaust = inlet + (rk.power / 1000.0f) * 2; // delta based on power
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
                float cpu_temp = inlet + 15 + (rand() % 10); // CPU runs 15-25°C above inlet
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
    }

    // ── Seed Automation Rules ──
    // Rule 1: Temperature → VAV Damper Control (P-controller)
    {
        AutomationRule r;
        r.id = "rule-temp-damper"; r.name = "Temperature → VAV Damper";
        r.description = "Adjusts VAV damper position based on temperature error from setpoint. "
                         "Simple proportional controller: position = 50 + (temp - target) × 10, clamped 10-100%.";
        r.trigger = {"property_change", "room", "current_temp_c", ""};
        r.condition = ""; // always fire for rooms
        r.script = R"(
local children = get_children(entity.id, "damper")
local error = entity.props.current_temp_c - entity.props.target_temp_c
local new_pos = clamp(50 + error * 10, 10, 100)
for _, child in ipairs(children) do
    set_property(child.id, "position_pct", new_pos)
end
)";
        r.category = "thermal";
        wg.rule_engine.addRule(r);
    }

    // Rule 2: Temperature Threshold → Alarm Event
    {
        AutomationRule r;
        r.id = "rule-temp-alarm"; r.name = "Temperature Alarm";
        r.description = "Emits a threshold_exceeded event when a temperature sensor reading "
                         "exceeds its max_threshold. Sets room to override mode.";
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
        wg.rule_engine.addRule(r);
    }

    // Rule 3: Motion Sensor → Light On
    {
        AutomationRule r;
        r.id = "rule-motion-light"; r.name = "Motion → Light On";
        r.description = "When a motion sensor detects movement, turns on the linked light "
                         "and sets brightness to 100%.";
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
        wg.rule_engine.addRule(r);
    }

    // Rule 4: No Motion Timeout → Light Off (periodic, checks all lights)
    {
        AutomationRule r;
        r.id = "rule-motion-light-off"; r.name = "No Motion → Light Off";
        r.description = "Periodically checks lights in auto_mode=motion. If the linked motion "
                         "sensor hasn't detected movement for off_delay_s seconds, turns the light off.";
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
        wg.rule_engine.addRule(r);
    }

    // Rule 5: CO2 → Increase Ventilation
    {
        AutomationRule r;
        r.id = "rule-co2-ventilation"; r.name = "CO2 → Increase Ventilation";
        r.description = "When room CO2 exceeds 1000 ppm, opens all dampers to 100% "
                         "and emits a CO2 alert event.";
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
        wg.rule_engine.addRule(r);
    }

    // Rule 6: Unoccupied → Eco Mode
    {
        AutomationRule r;
        r.id = "rule-occupancy-eco"; r.name = "Unoccupied → Eco Mode";
        r.description = "When a room becomes unoccupied, switches to eco mode and raises "
                         "the target temperature by 3°C to save energy.";
        r.trigger = {"property_change", "room", "current_occupancy", ""};
        r.condition = "entity.props.current_occupancy <= 0 and entity.props.energy_mode ~= \"eco\"";
        r.script = R"(
set_property(entity.id, "energy_mode", "eco")
set_property(entity.id, "target_temp_c", entity.props.target_temp_c + 3)
emit_event("eco_mode_activated", entity.id, '{"previous_mode":"' .. entity.props.energy_mode .. '"}')
)";
        r.category = "thermal";
        wg.rule_engine.addRule(r);
    }

    // Rule 7: Occupied → Normal Mode (restore from eco)
    {
        AutomationRule r;
        r.id = "rule-occupancy-normal"; r.name = "Occupied → Normal Mode";
        r.description = "When a room becomes occupied again while in eco mode, restores "
                         "normal energy mode and lowers target temperature by 3°C.";
        r.trigger = {"property_change", "room", "current_occupancy", ""};
        r.condition = "entity.props.current_occupancy > 0 and entity.props.energy_mode == \"eco\"";
        r.script = R"(
set_property(entity.id, "energy_mode", "normal")
set_property(entity.id, "target_temp_c", entity.props.target_temp_c - 3)
emit_event("eco_mode_deactivated", entity.id, '{}')
)";
        r.category = "thermal";
        wg.rule_engine.addRule(r);
    }

    // ── Datacenter Rules ──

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
        wg.rule_engine.addRule(r);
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
        wg.rule_engine.addRule(r);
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
        wg.rule_engine.addRule(r);
    }

    // ── BMS Ingress Demo Entities ──────────────────────────────────────────────
    // These entities will be updated by the Python ingress drivers.
    // Seeded with initial values so the GUI has data before drivers connect.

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

    // ── Seed Analytics Scripts ──────────────────────────────────────────────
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
        wg.analytics_scripts[as.id] = as;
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
        wg.analytics_scripts[as.id] = as;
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
        wg.analytics_scripts[as.id] = as;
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
        wg.analytics_scripts[as.id] = as;
    }

    // ── Seed ML Models ───────────────────────────────────────────────────────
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
        wg.ml_models[m.id] = m;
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
        wg.ml_models[m.id] = m;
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
        wg.ml_models[m.id] = m;
    }

    // ── Seed Workflow Definitions ────────────────────────────────────────────
    {
        WorkflowDef wf;
        wf.id = "wf-comfort-recovery";
        wf.label = "Comfort Recovery";
        wf.initial_step_id = "assess";
        wf.terminal_step_id = "resolved";
        wf.steps = {
            {"assess", "Assessing Deviation", "", "",
                {{"temp_deviation > 5", "emergency", ""}, {"temp_deviation <= 5", "adjust", ""}}},
            {"emergency", "Emergency Override", "", "",
                {{"temp_within_range", "monitoring", ""}}},
            {"adjust", "Adjusting Setpoints", "", "",
                {{"temp_within_range", "monitoring", ""}}},
            {"monitoring", "Monitoring Recovery", "", "",
                {{"comfort_score > 80", "resolved", ""}, {"timeout_15min", "escalate", ""}}},
            {"escalate", "Escalated", "", "",
                {{"manual_resolve", "resolved", ""}}},
            {"resolved", "Resolved", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }
    {
        WorkflowDef wf;
        wf.id = "wf-filter-maintenance";
        wf.label = "Filter Maintenance";
        wf.initial_step_id = "detected";
        wf.terminal_step_id = "completed";
        wf.steps = {
            {"detected", "Filter Dirty Detected", "", "",
                {{"acknowledged", "scheduled", ""}}},
            {"scheduled", "Maintenance Scheduled", "", "",
                {{"work_started", "in_progress", ""}}},
            {"in_progress", "Replacing Filter", "", "",
                {{"filter_replaced", "verification", ""}}},
            {"verification", "Verifying Airflow", "", "",
                {{"airflow_normal", "completed", ""}}},
            {"completed", "Completed", "", "", {}}
        };
        wg.workflow_defs[wf.id] = wf;
    }

    printf("  HVAC Demo: %zu entities, %zu relations, %zu principals, %zu rules, "
           "%zu analytics scripts, %zu ML models, %zu workflow defs\n",
           wg.entity_cache.size(), wg.relation_list.size(), wg.principals.size(),
           wg.rule_engine.rules.size(), wg.analytics_scripts.size(),
           wg.ml_models.size(), wg.workflow_defs.size());
}

// ════════════════════════════════════════════════════════════════════════════════
// §8  THERMAL SIMULATION
// ════════════════════════════════════════════════════════════════════════════════

static float outside_temp = 32.0f; // summer NYC

void hvacSimulationTick(WorldGraph& wg, float dt_game_seconds) {
    std::lock_guard<std::mutex> lock(wg.mtx);

    // For each room: thermal model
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
        std::string mode = room->getProperty("energy_mode").str_val;

        float thermal_mass = area * height * 1.2f * 1005; // air mass * specific heat (J/K)

        // Heat sources
        float q_occupancy = occupancy * 120; // W per person
        float q_solar = window_area * 200 * 0.3f; // simplified solar gain W
        float wall_area = 2 * (std::sqrt(area) * 4) * height; // approximate wall area
        float q_conduction = (outside_temp - temp) / r_value * wall_area; // W

        // HVAC cooling: find damper position for this room, and air handler supply temp
        float q_hvac = 0;
        auto dampers = wg.descendants(room->id, "damper");
        for (auto* damp : dampers) {
            float pos = damp->getProperty("position_pct").asNumber() / 100.0f;
            // Find linked duct
            std::string duct_id = damp->getProperty("linked_duct_id").str_val;
            if (!duct_id.empty()) {
                auto* duct = wg.getEntity(duct_id);
                if (duct) {
                    float cfm = duct->getProperty("current_cfm").asNumber() * pos;
                    // Find air handler feeding this duct
                    auto sources = wg.getSources(duct_id, "feeds_into");
                    float supply_temp = 14; // default
                    for (auto& src : sources) {
                        auto* ahu = wg.getEntity(src);
                        if (ahu && ahu->schema_id == "air_handler") {
                            supply_temp = ahu->getProperty("supply_temp_c").asNumber();
                            break;
                        }
                    }
                    // Q = cfm * 1.08 * (room_temp - supply_temp) in BTU/h, convert to W
                    q_hvac -= cfm * 1.08f * (temp - supply_temp) * 0.293f; // negative = cooling
                }
            }
        }

        // Net heat flux (W)
        float q_total = q_occupancy + q_solar + q_conduction + q_hvac;

        // Temperature change: dT = Q * dt / thermal_mass
        float dT = q_total * dt_game_seconds / thermal_mass;
        temp += dT;
        temp = std::max(10.0f, std::min(40.0f, temp)); // clamp

        // CO2 model: occupancy adds, ventilation removes
        float co2_add = occupancy * 0.04f * dt_game_seconds; // ~40L/h per person
        float co2_remove = 0;
        for (auto* damp : dampers) {
            float pos = damp->getProperty("position_pct").asNumber() / 100.0f;
            co2_remove += pos * 0.02f * dt_game_seconds;
        }
        co2 = std::max(400.0f, co2 + co2_add - co2_remove);

        // Humidity drift
        humidity += ((float)(rand() % 100 - 50) / 500.0f) * dt_game_seconds;
        humidity = std::max(20.0f, std::min(80.0f, humidity));

        // Comfort score (simplified PMV: 100 at target, drops with deviation)
        float temp_dev = std::abs(temp - target);
        float comfort = std::max(0.0f, 100.0f - temp_dev * 10.0f - std::max(0.0f, (co2 - 800) * 0.05f));

        // Update room properties
        room->setProperty("current_temp_c", Value::number(temp));
        room->setProperty("current_humidity", Value::number(humidity));
        room->setProperty("current_co2_ppm", Value::number(co2));
        room->setProperty("comfort_score", Value::number(comfort));

        // Update sensor readings to match room state
        for (auto* sensor : wg.descendants(room->id, "sensor")) {
            std::string stype = sensor->getProperty("sensor_type").str_val;
            if (stype == "temperature") sensor->setProperty("reading", Value::number(temp));
            else if (stype == "humidity") sensor->setProperty("reading", Value::number(humidity));
            else if (stype == "co2") sensor->setProperty("reading", Value::number(co2));
            else if (stype == "occupancy") sensor->setProperty("reading", Value::number(occupancy));
        }

        wg.syncEntityToRedis(room->id);

        // ── Rule engine: evaluate property_change rules for this room ──
        wg.rule_engine.evaluateRules(room->id, "property_change", "current_temp_c", wg);
        wg.rule_engine.evaluateRules(room->id, "property_change", "current_co2_ppm", wg);
        wg.rule_engine.evaluateRules(room->id, "property_change", "current_occupancy", wg);

        // Evaluate threshold rules for each sensor in this room
        for (auto* sensor : wg.descendants(room->id, "sensor")) {
            wg.rule_engine.evaluateRules(sensor->id, "threshold", "reading", wg);
        }
    }

    // Simulate occupancy changes (random walk)
    static int tick_counter = 0;
    if (++tick_counter % 10 == 0) { // every ~5 seconds
        for (auto* room : rooms) {
            float occ = room->getProperty("current_occupancy").asNumber();
            float max_occ = room->getProperty("occupancy_max").asNumber();
            occ += (rand() % 3) - 1;
            occ = std::max(0.0f, std::min(max_occ, occ));
            room->setProperty("current_occupancy", Value::number(occ));
        }
    }

    // ── Movement simulation: use persistent walkers for coherent trails ──
    // Motion sensors detect the nearest walker in their room
    for (auto* room : rooms) {
        float occ = room->getProperty("current_occupancy").asNumber();
        auto motions = wg.descendants(room->id, "sensor");
        for (auto* ms : motions) {
            if (ms->getProperty("sensor_type").str_val != "motion") continue;
            if (occ >= 1) {
                // Find nearest active walker in this room (set by OccupantSimulation)
                ms->setProperty("reading", Value::number(1));
                ms->setProperty("last_motion_ms", Value::number((double)now_ms()));
            } else {
                ms->setProperty("reading", Value::number(0));
            }
            wg.syncEntityToRedis(ms->id);
            wg.rule_engine.evaluateRules(ms->id, "property_change", "last_motion_ms", wg);
        }
    }

    // ── Periodic rules (e.g. light-off timeout check) ──
    wg.rule_engine.evaluatePeriodicRules(wg);

    // AC unit power tracking — derived from total cooling load
    auto ac_units = wg.queryBySchema("ac_unit");
    for (auto* ac : ac_units) {
        float power = ac->getProperty("current_power_w").asNumber();
        // Small realistic drift (±50W) from thermal inertia
        power += ((rand() % 100) - 50);
        power = std::max(5000.0f, std::min(12000.0f, power));
        ac->setProperty("current_power_w", Value::number(power));
        wg.syncEntityToRedis(ac->id);
    }

    // ── Datacenter rack thermal simulation ──
    auto racks = wg.queryBySchema("rack");
    for (auto* rack : racks) {
        float load = rack->getProperty("cpu_load_pct").asNumber();
        float max_power = rack->getProperty("max_power_w").asNumber();
        float power = max_power * (0.3f + 0.7f * load / 100.0f); // idle + load-proportional

        // Simulate load fluctuation (realistic: small drift + occasional spikes)
        float load_delta = ((rand() % 100) - 50) / 25.0f; // ±2%
        if (rand() % 100 < 5) load_delta += (rand() % 20) - 5; // occasional spike
        load = std::max(5.0f, std::min(100.0f, load + load_delta));

        // Inlet temp from datacenter room
        float room_temp = 20;
        auto* parent = wg.getEntity(rack->parent_id);
        if (parent) room_temp = parent->getProperty("current_temp_c").asNumber();

        // Exhaust = inlet + heat rise (proportional to power)
        float inlet = room_temp + (load / 100.0f) * 2.0f; // slight rise through rack row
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
            float cpu_temp = inlet + 10 + nload * 0.25f; // 10-35°C above inlet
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

        // Trigger rules for rack property changes
        wg.rule_engine.evaluateRules(rack->id, "property_change", "exhaust_temp_c", wg);
        wg.rule_engine.evaluateRules(rack->id, "property_change", "cpu_load_pct", wg);
    }

    // ── BMS Meter Simulation ─────────────────────────────────────────────────
    // Simulate live readings for power meters, substation, utility meters
    // so the GUI stays dynamic even without real ingress drivers.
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

    // ── Declarative Engine: advance workflows, run periodic analytics & ML ────
    wg.advanceWorkflows();
    wg.runPeriodicAnalytics();
    wg.runPeriodicMLModels();
    wg.rule_engine.evaluatePeriodicRules(wg);
}

// ════════════════════════════════════════════════════════════════════════════════
// §9  SCHEMA VISUAL METADATA
// ════════════════════════════════════════════════════════════════════════════════

struct SchemaVisualMeta { std::string icon_url, model_url; };
std::unordered_map<std::string, SchemaVisualMeta> schema_visuals;

void initSchemaVisuals() {
    schema_visuals["building"]    = {"/assets/icons/building.svg", ""};
    schema_visuals["floor"]       = {"/assets/icons/floor.svg", ""};
    schema_visuals["room"]        = {"/assets/icons/room.svg", ""};
    schema_visuals["sensor"]      = {"/assets/icons/sensor.svg", ""};
    schema_visuals["ac_unit"]     = {"/assets/icons/ac_unit.svg", ""};
    schema_visuals["thermostat"]  = {"/assets/icons/thermostat.svg", ""};
    schema_visuals["hvac_duct"]   = {"/assets/icons/duct.svg", ""};
    schema_visuals["damper"]      = {"/assets/icons/damper.svg", ""};
    schema_visuals["air_handler"] = {"/assets/icons/air_handler.svg", ""};
    schema_visuals["chiller"]     = {"/assets/icons/chiller.svg", ""};
    schema_visuals["light"]       = {"/assets/icons/light.svg", ""};
    schema_visuals["rack"]        = {"/assets/icons/rack.svg", ""};
    schema_visuals["cpu_node"]    = {"/assets/icons/cpu_node.svg", ""};
}

// ════════════════════════════════════════════════════════════════════════════════
// §10  MAIN — HTTP ROUTES + SIMULATION
// ════════════════════════════════════════════════════════════════════════════════

int main() {
    printf("═══ Surds HVAC Digital Twin Server ═══\n");

    // Connect to Redis
    Redis redis("127.0.0.1", 6379);
    if (!redis.ok()) {
        fprintf(stderr, "FATAL: Cannot connect to Redis on localhost:6379\n");
        return 1;
    }
    printf("  Redis: connected\n");

    // Flush old data and create fresh world
    redis.flushdb();

    WorldGraph wg(redis);
    registerHVACSchemas(wg);
    initSchemaVisuals();
    setupHVACDemo(wg);

    // Initialize movement analytics — create room grids from room bounds
    MovementAnalytics analytics;
    {
        std::lock_guard<std::mutex> lock(wg.mtx);
        for (auto& [id, e] : wg.entity_cache) {
            if (e.schema_id == "room" && e.bounds) {
                analytics.initRoomGrid(id, e.bounds->min.x, e.bounds->min.z,
                                            e.bounds->max.x, e.bounds->max.z);
            }
        }
    }
    printf("  Analytics: %zu room grids\n", analytics.room_grids.size());
    printf("  World: ready\n");

    // Occupant simulation (persistent walkers for coherent trails)
    OccupantSimulation occupants;
    {
        std::lock_guard<std::mutex> lock(wg.mtx);
        occupants.syncToOccupancy(wg);
    }

    // Simulation thread
    std::atomic<bool> running{true};
    std::atomic<uint64_t> tick_count{0};
    std::thread sim_thread([&]() {
        while (running) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            hvacSimulationTick(wg, 120); // 500ms real = 2min game time

            // Step occupant walkers and feed trail into analytics
            {
                std::lock_guard<std::mutex> lock(wg.mtx);
                occupants.syncToOccupancy(wg);
                occupants.step(120.0f, wg, analytics, now_ms()); // 120 game-seconds per tick

                // Update motion sensor detection_x/y from nearest walker
                for (auto& w : occupants.walkers) {
                    if (!w.active) continue;
                    auto motions = wg.descendants(w.room_id, "sensor");
                    for (auto* ms : motions) {
                        if (ms->getProperty("sensor_type").str_val != "motion") continue;
                        ms->setProperty("detection_x", Value::number(w.x));
                        ms->setProperty("detection_y", Value::number(w.y));
                    }
                }
            }
            tick_count++;
        }
    });

    // HTTP Server
    crow::SimpleApp app;

    // Serve GUI
    CROW_ROUTE(app, "/")([]() {
        std::ifstream f("../client/hvac.html");
        if (!f.is_open()) f.open("client/hvac.html");
        if (!f.is_open()) return crow::response(404, "hvac.html not found");
        std::string html((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto resp = crow::response(200, html);
        resp.set_header("Content-Type", "text/html");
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
        auto endsWith = [](const std::string& s, const std::string& suffix) { return s.size() >= suffix.size() && s.compare(s.size()-suffix.size(), suffix.size(), suffix) == 0; };
        if (endsWith(path, ".svg")) resp.set_header("Content-Type", "image/svg+xml");
        else if (endsWith(path, ".png")) resp.set_header("Content-Type", "image/png");
        else if (endsWith(path, ".json")) resp.set_header("Content-Type", "application/json");
        return resp;
    });

    // ── State ──
    CROW_ROUTE(app, "/state")([&wg, &tick_count](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        std::string principal = req.url_params.get("principal") ? req.url_params.get("principal") : "";
        json state;
        state["tick"] = tick_count.load();
        state["schemas"] = json::object();
        for (auto& [id, s] : wg.schema_cache) {
            auto sj = s.toJson();
            if (schema_visuals.count(id)) { sj["icon"] = schema_visuals[id].icon_url; sj["model"] = schema_visuals[id].model_url; }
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

    // ── Schemas ──
    // ── Geometry (bounds + position) update ──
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

    CROW_ROUTE(app, "/schemas")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json result = json::object();
        for (auto& [id, s] : wg.schema_cache) {
            auto sj = s.toJson();
            if (schema_visuals.count(id)) { sj["icon"] = schema_visuals[id].icon_url; sj["model"] = schema_visuals[id].model_url; }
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

    // ── Movement Analytics ──
    CROW_ROUTE(app, "/analytics/trail")([&analytics](const crow::request& req) {
        int limit = req.url_params.get("limit") ? std::stoi(req.url_params.get("limit")) : 500;
        return crow::response(200, analytics.trailJson(limit).dump());
    });

    CROW_ROUTE(app, "/analytics/dwell")([&analytics]() {
        return crow::response(200, analytics.dwellJson().dump());
    });

    CROW_ROUTE(app, "/analytics/heatmap")([&analytics]() {
        return crow::response(200, analytics.heatmapGridsJson().dump());
    });

    CROW_ROUTE(app, "/analytics/summary")([&analytics, &wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json summary;
        summary["trail_size"] = analytics.trail.size();
        summary["room_grids"] = analytics.room_grids.size();

        // Light status summary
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
        summary["dwell"] = analytics.dwellJson();
        return crow::response(200, summary.dump());
    });

    // ── Automation Rules ──
    CROW_ROUTE(app, "/automations")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        return crow::response(200, wg.rule_engine.toJson().dump());
    });

    CROW_ROUTE(app, "/automation/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* r = wg.rule_engine.getRule(id);
        if (!r) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, r->toJson().dump());
    });

    CROW_ROUTE(app, "/automation").methods("POST"_method)
    ([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, R"({"error":"invalid json"})");
        auto rule = AutomationRule::fromJson(j);
        if (rule.id.empty()) return crow::response(400, R"({"error":"rule id required"})");
        if (wg.rule_engine.getRule(rule.id)) return crow::response(409, R"({"error":"rule already exists"})");
        wg.rule_engine.addRule(rule);
        return crow::response(201, rule.toJson().dump());
    });

    CROW_ROUTE(app, "/automation/<str>").methods("PUT"_method)
    ([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* existing = wg.rule_engine.getRule(id);
        if (!existing) return crow::response(404, R"({"error":"rule not found"})");
        auto j = json::parse(req.body, nullptr, false);
        if (j.is_discarded()) return crow::response(400, R"({"error":"invalid json"})");
        // Update fields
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
        if (!wg.rule_engine.removeRule(id)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/automation/<str>/enable").methods("POST"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine.enableRule(id, true)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true,"enabled":true})");
    });

    CROW_ROUTE(app, "/automation/<str>/disable").methods("POST"_method)
    ([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        if (!wg.rule_engine.enableRule(id, false)) return crow::response(404, R"({"error":"rule not found"})");
        return crow::response(200, R"({"ok":true,"enabled":false})");
    });

    CROW_ROUTE(app, "/automation/<str>/history")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto* r = wg.rule_engine.getRule(id);
        if (!r) return crow::response(404, R"({"error":"rule not found"})");
        json arr = json::array();
        for (auto& h : r->history) {
            arr.push_back({{"timestamp",h.timestamp},{"entity_id",h.entity_id},
                {"entity_label",h.entity_label},{"actions",h.actions_taken}});
        }
        return crow::response(200, arr.dump());
    });

    // ── Workflows ──
    CROW_ROUTE(app, "/workflows")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json j = json::object();
        json defs = json::array();
        for (auto& [id, wd] : wg.workflow_defs) defs.push_back(wd.toJson());
        j["definitions"] = defs;
        json insts = json::array();
        for (auto& [id, wi] : wg.workflow_instances) insts.push_back(wi.toJson());
        j["instances"] = insts;
        return crow::response(200, j.dump());
    });

    // ── Workflow definition CRUD ──
    CROW_ROUTE(app, "/workflows").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto wd = WorkflowDef::fromJson(j);
            if (wd.id.empty()) wd.id = "wf-" + std::to_string(now_ms());
            wg.workflow_defs[wd.id] = wd;
            return crow::response(200, wd.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/workflow/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto wd = WorkflowDef::fromJson(j);
            wd.id = id;
            wg.workflow_defs[id] = wd;
            return crow::response(200, wd.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/workflow/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = wg.workflow_defs.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    // ── Workflow instance management ──
    CROW_ROUTE(app, "/workflow/<str>/start").methods("POST"_method)([&wg](const crow::request& req, const std::string& def_id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_defs.find(def_id);
        if (it == wg.workflow_defs.end()) return crow::response(404, R"({"error":"workflow def not found"})");
        auto& def = it->second;
        WorkflowInstance inst;
        inst.id = "wi-" + std::to_string(now_ms());
        inst.def_id = def_id;
        inst.current_step_id = def.initial_step_id;
        inst.status = "running";
        inst.started_at = now_ms();
        // Parse optional contract_id from body
        try { auto b = json::parse(req.body); if (b.contains("contract_id")) inst.contract_id = b["contract_id"]; } catch (...) {}
        wg.workflow_instances[inst.id] = inst;
        return crow::response(200, inst.toJson().dump());
    });

    CROW_ROUTE(app, "/workflow/instance/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_instances.find(id);
        if (it == wg.workflow_instances.end()) return crow::response(404, R"({"error":"instance not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/workflow/instance/<str>/advance").methods("POST"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.workflow_instances.find(id);
        if (it == wg.workflow_instances.end()) return crow::response(404, R"({"error":"instance not found"})");
        try {
            auto b = json::parse(req.body);
            if (b.contains("step")) it->second.current_step_id = b["step"];
            if (b.contains("status")) it->second.status = b["status"];
            if (b.contains("state")) it->second.state = b["state"];
            it->second.updated_at = now_ms();
        } catch (...) { return crow::response(400, R"({"error":"bad json"})"); }
        return crow::response(200, it->second.toJson().dump());
    });

    // ── Analytics Scripts ──
    CROW_ROUTE(app, "/analytics/scripts")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, s] : wg.analytics_scripts) arr.push_back(s.toJson());
        return crow::response(200, arr.dump());
    });

    CROW_ROUTE(app, "/analytics/scripts").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto s = AnalyticsScript::fromJson(j);
            if (s.id.empty()) s.id = "as-" + std::to_string(now_ms());
            wg.analytics_scripts[s.id] = s;
            return crow::response(200, s.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.analytics_scripts.find(id);
        if (it == wg.analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.analytics_scripts.find(id);
        if (it == wg.analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        try {
            auto j = json::parse(req.body);
            auto s = AnalyticsScript::fromJson(j);
            s.id = id;
            s.results = std::move(it->second.results);
            s.run_count = it->second.run_count;
            wg.analytics_scripts[id] = s;
            return crow::response(200, s.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = wg.analytics_scripts.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>/run").methods("POST"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.analytics_scripts.find(id);
        if (it == wg.analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        wg.runAnalyticsScript(id);
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/analytics/scripts/<str>/results")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.analytics_scripts.find(id);
        if (it == wg.analytics_scripts.end()) return crow::response(404, R"({"error":"not found"})");
        json arr = json::array();
        for (auto& r : it->second.results)
            arr.push_back({{"timestamp", r.timestamp}, {"entity_id", r.entity_id}, {"data", r.data}});
        return crow::response(200, arr.dump());
    });

    // ── ML Models ──
    CROW_ROUTE(app, "/ml/models")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, m] : wg.ml_models) arr.push_back(m.toJson());
        return crow::response(200, arr.dump());
    });

    CROW_ROUTE(app, "/ml/models").methods("POST"_method)([&wg](const crow::request& req) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        try {
            auto j = json::parse(req.body);
            auto m = MLModel::fromJson(j);
            if (m.id.empty()) m.id = "ml-" + std::to_string(now_ms());
            wg.ml_models[m.id] = m;
            return crow::response(200, m.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/ml/models/<str>")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.ml_models.find(id);
        if (it == wg.ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, it->second.toJson().dump());
    });

    CROW_ROUTE(app, "/ml/models/<str>").methods("PUT"_method)([&wg](const crow::request& req, const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.ml_models.find(id);
        if (it == wg.ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        try {
            auto j = json::parse(req.body);
            auto m = MLModel::fromJson(j);
            m.id = id;
            m.history = std::move(it->second.history);
            m.inference_count = it->second.inference_count;
            wg.ml_models[id] = m;
            return crow::response(200, m.toJson().dump());
        } catch (std::exception& e) { return crow::response(400, json({{"error", e.what()}}).dump()); }
    });

    CROW_ROUTE(app, "/ml/models/<str>").methods("DELETE"_method)([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto erased = wg.ml_models.erase(id);
        if (!erased) return crow::response(404, R"({"error":"not found"})");
        return crow::response(200, R"({"ok":true})");
    });

    CROW_ROUTE(app, "/ml/models/<str>/infer/<str>").methods("POST"_method)([&wg](const std::string& model_id, const std::string& entity_id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.ml_models.find(model_id);
        if (it == wg.ml_models.end()) return crow::response(404, R"({"error":"model not found"})");
        json result = wg.runMLInference(model_id, entity_id);
        return crow::response(200, result.dump());
    });

    CROW_ROUTE(app, "/ml/models/<str>/history")([&wg](const std::string& id) {
        std::lock_guard<std::mutex> lock(wg.mtx);
        auto it = wg.ml_models.find(id);
        if (it == wg.ml_models.end()) return crow::response(404, R"({"error":"not found"})");
        json arr = json::array();
        for (auto& r : it->second.history)
            arr.push_back({{"timestamp", r.timestamp}, {"entity_id", r.entity_id},
                {"input", r.input}, {"output", r.output}, {"latency_ms", r.latency_ms}});
        return crow::response(200, arr.dump());
    });

    // ── SSH execution log ──
    CROW_ROUTE(app, "/ssh/log")([]() {
        std::lock_guard<std::mutex> lock(ssh_log_mtx);
        json arr = json::array();
        for (auto& r : ssh_log) {
            arr.push_back({{"ts", r.timestamp}, {"host", r.host}, {"user", r.user},
                           {"command", r.command}, {"exit_code", r.exit_code},
                           {"output", r.output}, {"triggered_by", r.triggered_by}});
        }
        return crow::response(200, arr.dump());
    });

    // ── Datacenter rack dashboard ──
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

    // ── Ingress Status: BMS protocol meters ──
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

    // ── HVAC-specific: dashboard ──
    CROW_ROUTE(app, "/hvac/dashboard")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json dash;

        // Per-floor summary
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

        // Energy summary
        float total_power = 0;
        auto ac_units = wg.queryBySchema("ac_unit");
        for (auto* ac : ac_units) total_power += ac->getProperty("current_power_w").asNumber();
        auto chillers = wg.queryBySchema("chiller");
        for (auto* ch : chillers) total_power += ch->getProperty("power_kw").asNumber() * 1000;
        dash["total_power_w"] = total_power;
        dash["total_power_kw"] = total_power / 1000;

        // Alert count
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

    // ── Principals ──
    CROW_ROUTE(app, "/principals")([&wg]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json arr = json::array();
        for (auto& [id, p] : wg.principals) arr.push_back(p.toJson());
        return crow::response(200, arr.dump());
    });

    // ── Reset ──
    CROW_ROUTE(app, "/reset").methods("POST"_method)
    ([&wg, &redis, &tick_count]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        wg.entity_cache.clear(); wg.relation_list.clear(); wg.rel_by_entity.clear();
        wg.by_schema.clear(); wg.by_parent.clear(); wg.principals.clear();
        wg.event_history.clear(); wg.workflow_defs.clear(); wg.workflow_instances.clear();
        wg.schema_cache.clear();
        redis.flushdb();
        registerHVACSchemas(wg);
        initSchemaVisuals();
        setupHVACDemo(wg);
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
        return crow::response(200, j.dump());
    });

    printf("  Server: starting on http://localhost:9090\n");
    app.port(9090).multithreaded().run();

    running = false;
    sim_thread.join();
    return 0;
}
