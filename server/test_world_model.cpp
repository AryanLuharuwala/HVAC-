// ════════════════════════════════════════════════════════════════════════════════
// Tests for Surds World Model
// Compile: g++ -std=c++17 -o test_world_model test_world_model.cpp -I/usr/include
// ════════════════════════════════════════════════════════════════════════════════

#include "world_model.cpp"
#include <iostream>
#include <cassert>

static int tests_passed = 0;
static int tests_failed = 0;

#define TEST(name) \
    std::cout << "  " << #name << "... "; \
    try { test_##name(); tests_passed++; std::cout << "OK\n"; } \
    catch (const std::exception& e) { tests_failed++; std::cout << "FAIL: " << e.what() << "\n"; } \
    catch (...) { tests_failed++; std::cout << "FAIL (unknown)\n"; }

#define ASSERT(cond) \
    if (!(cond)) throw std::runtime_error(std::string("assertion failed: ") + #cond + " at line " + std::to_string(__LINE__))

#define ASSERT_EQ(a, b) \
    if ((a) != (b)) throw std::runtime_error(std::string("expected ") + std::to_string(b) + " got " + std::to_string(a) + " at line " + std::to_string(__LINE__))

// ── §1 Value System ─────────────────────────────────────────────

void test_value_types() {
    auto s = Value::string("hello");
    ASSERT(s.type == ValueType::STRING);
    ASSERT(s.str_val == "hello");

    auto n = Value::number(42.5);
    ASSERT(n.type == ValueType::NUMBER);
    ASSERT(n.asNumber() == 42.5);

    auto b = Value::boolean(true);
    ASSERT(b.type == ValueType::BOOL);
    ASSERT(b.bool_val == true);

    auto v = Value::vec3(1.0f, 2.0f, 3.0f);
    ASSERT(v.type == ValueType::VEC3);
    ASSERT(v.vec3_val.x == 1.0f);

    auto nil = Value::nil();
    ASSERT(nil.isNil());

    auto ts = Value::timestamp(1234567890);
    ASSERT(ts.type == ValueType::TIMESTAMP);
    ASSERT(ts.ts_val == 1234567890);

    auto ref = Value::entityRef("entity-01");
    ASSERT(ref.type == ValueType::ENTITY_REF);
    ASSERT(ref.str_val == "entity-01");
}

void test_value_json_roundtrip() {
    auto original = Value::number(3.14);
    json j = original.toJson();
    auto restored = Value::fromJson(j);
    ASSERT(restored.type == ValueType::NUMBER);
    ASSERT(std::abs(restored.num_val - 3.14) < 0.001);

    auto s = Value::string("test");
    ASSERT(Value::fromJson(s.toJson()).str_val == "test");

    auto v = Value::vec3(1, 2, 3);
    auto rv = Value::fromJson(v.toJson());
    ASSERT(rv.vec3_val.x == 1.0f && rv.vec3_val.z == 3.0f);
}

// ── §2 PropertyDef & Constraints ────────────────────────────────

void test_property_validation() {
    PropertyDef pd;
    pd.name = "temperature";
    pd.type = ValueType::NUMBER;
    pd.constraints = {{"min", -40}, {"max", 100}};

    ASSERT(pd.validate(Value::number(25)));
    ASSERT(pd.validate(Value::number(-40)));
    ASSERT(!pd.validate(Value::number(101)));
    ASSERT(!pd.validate(Value::number(-41)));
}

void test_property_enum_constraint() {
    PropertyDef pd;
    pd.name = "status";
    pd.type = ValueType::STRING;
    pd.constraints = {{"enum", {"active", "inactive", "maintenance"}}};

    ASSERT(pd.validate(Value::string("active")));
    ASSERT(!pd.validate(Value::string("broken")));
}

// ── §3 Schema & SchemaRegistry ──────────────────────────────────

void test_schema_registry() {
    SchemaRegistry reg;

    Schema s;
    s.id = "building";
    s.label = "Building";
    s.traits = {"spatial", "container"};
    s.allowed_children = {"floor"};

    PropertyDef pd;
    pd.name = "name";
    pd.type = ValueType::STRING;
    pd.required = true;
    s.properties.push_back(pd);

    ASSERT(reg.add(s));
    ASSERT(!reg.add(s));  // duplicate

    auto* got = reg.get("building");
    ASSERT(got != nullptr);
    ASSERT(got->hasTrait("spatial"));
    ASSERT(!got->hasTrait("mobile"));
    ASSERT(got->findProperty("name") != nullptr);
    ASSERT(got->findProperty("nonexistent") == nullptr);

    ASSERT(reg.remove("building"));
    ASSERT(reg.get("building") == nullptr);
}

void test_schema_json_roundtrip() {
    Schema s;
    s.id = "sensor";
    s.label = "Sensor Node";
    s.traits = {"spatial", "mobile"};
    PropertyDef pd;
    pd.name = "reading";
    pd.type = ValueType::NUMBER;
    s.properties.push_back(pd);

    ChannelDef cd;
    cd.name = "data_in";
    cd.direction = ChannelDirection::IN;
    s.channels.push_back(cd);

    json j = s.toJson();
    Schema restored = Schema::fromJson(j);
    ASSERT(restored.id == "sensor");
    ASSERT(restored.traits.size() == 2);
    ASSERT(restored.properties.size() == 1);
    ASSERT(restored.channels.size() == 1);
}

// ── §4 Entity & EntityStore ─────────────────────────────────────

void test_entity_store_crud() {
    SchemaRegistry reg;
    Schema s;
    s.id = "thing";
    s.label = "Thing";
    PropertyDef pd;
    pd.name = "color";
    pd.type = ValueType::STRING;
    pd.default_value = Value::string("red");
    s.properties.push_back(pd);
    reg.add(s);

    EntityStore store;
    auto* e = store.create("t1", "thing", "", *reg.get("thing"));
    ASSERT(e != nullptr);
    ASSERT(e->id == "t1");
    ASSERT(e->getProperty("color").str_val == "red");  // default applied

    e->setProperty("color", Value::string("blue"));
    ASSERT(e->getProperty("color").str_val == "blue");

    ASSERT(store.get("t1") != nullptr);
    ASSERT(store.get("nonexistent") == nullptr);

    // Duplicate creation fails
    ASSERT(store.create("t1", "thing", "", *reg.get("thing")) == nullptr);
}

void test_entity_parent_child() {
    SchemaRegistry reg;
    Schema parent_schema;
    parent_schema.id = "building";
    parent_schema.allowed_children = {"floor"};
    reg.add(parent_schema);

    Schema child_schema;
    child_schema.id = "floor";
    reg.add(child_schema);

    EntityStore store;
    auto* building = store.create("b1", "building", "", *reg.get("building"));
    auto* floor = store.create("f1", "floor", "b1", *reg.get("floor"));

    ASSERT(building->children.size() == 1);
    ASSERT(building->children[0] == "f1");

    auto children = store.queryByParent("b1");
    ASSERT(children.size() == 1);

    auto ancestry = store.ancestry("f1");
    ASSERT(ancestry.size() == 2);  // f1, b1

    // Remove child
    store.remove("f1");
    building = store.get("b1");
    ASSERT(building->children.empty());
}

void test_entity_output_queue() {
    SchemaRegistry reg;
    Schema s;
    s.id = "agent";
    reg.add(s);

    EntityStore store;
    auto* e = store.create("a1", "agent", "", *reg.get("agent"));
    e->pushOutput("nav_command", Value::string("turn_left"));
    e->pushOutput("warning", Value::string("obstacle"));

    ASSERT(e->output_queue.size() == 2);
    ASSERT(e->output_queue[0].first == "nav_command");
    ASSERT(e->output_queue[0].second.str_val == "turn_left");
}

// ── §5 Spatial Index ────────────────────────────────────────────

void test_spatial_index_radius_query() {
    EntityStore store;
    SchemaRegistry reg;
    Schema s;
    s.id = "point";
    s.traits = {"spatial"};
    reg.add(s);

    store.create("p1", "point", "", *reg.get("point"));
    store.get("p1")->position = Vec3f{0, 0, 0};
    store.create("p2", "point", "", *reg.get("point"));
    store.get("p2")->position = Vec3f{10, 0, 0};
    store.create("p3", "point", "", *reg.get("point"));
    store.get("p3")->position = Vec3f{100, 0, 0};

    SpatialIndex idx(50.0f);
    idx.update("p1", {0, 0, 0});
    idx.update("p2", {10, 0, 0});
    idx.update("p3", {100, 0, 0});

    auto near = idx.queryRadius({0, 0, 0}, 15.0f, store);
    ASSERT(near.size() == 2);  // p1, p2

    auto far = idx.queryRadius({0, 0, 0}, 5.0f, store);
    ASSERT(far.size() == 1);  // p1 only
}

void test_spatial_index_move() {
    EntityStore store;
    SchemaRegistry reg;
    Schema s;
    s.id = "mover";
    reg.add(s);
    store.create("m1", "mover", "", *reg.get("mover"));
    store.get("m1")->position = Vec3f{0, 0, 0};

    SpatialIndex idx(50.0f);
    idx.update("m1", {0, 0, 0});
    auto r1 = idx.queryRadius({0, 0, 0}, 5.0f, store);
    ASSERT(r1.size() == 1);

    // Move far away
    store.get("m1")->position = Vec3f{500, 500, 500};
    idx.update("m1", {500, 500, 500});
    auto r2 = idx.queryRadius({0, 0, 0}, 5.0f, store);
    ASSERT(r2.size() == 0);

    auto r3 = idx.queryRadius({500, 500, 500}, 5.0f, store);
    ASSERT(r3.size() == 1);
}

// ── §6-§8 Dataflow Graph ────────────────────────────────────────

void test_dataflow_graph_topo_sort() {
    DataflowGraph g;

    DataflowNode a; a.id = "a"; a.processor_ref = "passthrough";
    DataflowNode b; b.id = "b"; b.processor_ref = "passthrough";
    DataflowNode c; c.id = "c"; c.processor_ref = "passthrough";
    g.addNode(a);
    g.addNode(b);
    g.addNode(c);

    DataflowEdge e1; e1.id = "e1"; e1.source_node_id = "a"; e1.target_node_id = "b";
    DataflowEdge e2; e2.id = "e2"; e2.source_node_id = "b"; e2.target_node_id = "c";
    g.addEdge(e1);
    g.addEdge(e2);

    auto order = g.topologicalSort();
    ASSERT(order.size() == 3);
    // a must come before b, b before c
    size_t pos_a = 0, pos_b = 0, pos_c = 0;
    for (size_t i = 0; i < order.size(); ++i) {
        if (order[i] == "a") pos_a = i;
        if (order[i] == "b") pos_b = i;
        if (order[i] == "c") pos_c = i;
    }
    ASSERT(pos_a < pos_b);
    ASSERT(pos_b < pos_c);
}

void test_dataflow_cycle_detection() {
    DataflowGraph g;
    DataflowNode a; a.id = "a";
    DataflowNode b; b.id = "b";
    g.addNode(a);
    g.addNode(b);

    DataflowEdge e1; e1.id = "e1"; e1.source_node_id = "a"; e1.target_node_id = "b";
    DataflowEdge e2; e2.id = "e2"; e2.source_node_id = "b"; e2.target_node_id = "a";
    g.addEdge(e1);
    g.addEdge(e2);

    auto order = g.topologicalSort();
    ASSERT(order.empty());  // cycle detected
}

// ── §9 Event System ─────────────────────────────────────────────

void test_event_bus() {
    EventBus bus;
    bus.registerDef({"temperature_alert", "sensor", {}, "warning"});

    int callback_count = 0;
    bus.subscribe("temperature_alert", [&](const Event& ev) {
        callback_count++;
        ASSERT(ev.entity_id == "sensor-01");
    });

    bus.emit("temperature_alert", "sensor-01", Value::number(95.0));
    ASSERT(callback_count == 1);

    auto history = bus.getHistory("sensor-01");
    ASSERT(history.size() == 1);
    ASSERT(history[0]->payload.num_val == 95.0);
}

void test_event_wildcard() {
    EventBus bus;
    int count = 0;
    bus.subscribe("*", [&](const Event&) { count++; });

    bus.emit("event_a", "e1", Value::nil());
    bus.emit("event_b", "e2", Value::nil());
    ASSERT(count == 2);
}

// ── §10 Relations ───────────────────────────────────────────────

void test_relations() {
    RelationIndex idx;
    idx.add({.type = "monitors", .source_id = "sensor-01", .target_id = "zone-A"});
    idx.add({.type = "monitors", .source_id = "sensor-02", .target_id = "zone-A"});
    idx.add({.type = "adjacent_to", .source_id = "zone-A", .target_id = "zone-B"});

    auto rels = idx.getRelations("zone-A");
    ASSERT(rels.size() == 3);  // 2 as target of monitors, 1 as source of adjacent_to

    auto targets = idx.getTargets("sensor-01", "monitors");
    ASSERT(targets.size() == 1);
    ASSERT(targets[0] == "zone-A");

    auto sources = idx.getSources("zone-A", "monitors");
    ASSERT(sources.size() == 2);
}

void test_relation_remove() {
    RelationIndex idx;
    idx.add({.type = "link", .source_id = "a", .target_id = "b"});
    idx.add({.type = "link", .source_id = "b", .target_id = "c"});
    idx.add({.type = "other", .source_id = "a", .target_id = "c"});

    ASSERT(idx.relations.size() == 3);
    ASSERT(idx.remove("a", "b", "link"));
    ASSERT(idx.relations.size() == 2);

    auto targets = idx.getTargets("a", "link");
    ASSERT(targets.empty());

    // other relation still exists
    auto other = idx.getTargets("a", "other");
    ASSERT(other.size() == 1);
}

// ── §12 Mutation Log ────────────────────────────────────────────

void test_mutation_log() {
    MutationLog log;

    Mutation m1;
    m1.type = MutationType::SET_PROPERTY;
    m1.entity_id = "e1";
    m1.key = "temp";
    m1.value = Value::number(25.0);
    log.record(m1);

    Mutation m2;
    m2.type = MutationType::SET_POSITION;
    m2.entity_id = "e1";
    m2.value = Value::vec3(1, 2, 3);
    log.record(m2);

    auto history = log.forEntity("e1");
    ASSERT(history.size() == 2);

    auto since = log.since(2);
    ASSERT(since.size() == 1);
    ASSERT(since[0]->key == "");  // SET_POSITION has no key
}

// ── §13 Built-in Processors ────────────────────────────────────

void test_builtin_passthrough() {
    auto& procs = builtinProcessors();
    Entity dummy;
    EntityStore store;

    json input = {{"value", 42}};
    auto output = procs["passthrough"](input, {}, dummy, store);
    ASSERT(output["value"] == 42);
}

void test_builtin_threshold() {
    auto& procs = builtinProcessors();
    Entity dummy;
    EntityStore store;

    json config = {{"field", "temp"}, {"threshold", 80.0}, {"operator", ">"}, {"severity", "critical"}};

    auto ok = procs["threshold"]({{"temp", 50.0}}, config, dummy, store);
    ASSERT(ok["alert"] == false);

    auto alert = procs["threshold"]({{"temp", 95.0}}, config, dummy, store);
    ASSERT(alert["alert"] == true);
    ASSERT(alert["severity"] == "critical");
}

void test_builtin_accumulator() {
    auto& procs = builtinProcessors();
    Entity e;
    e.id = "sensor";
    e.properties["_acc_sum"] = Value::number(100.0);
    e.properties["_acc_count"] = Value::number(4.0);
    EntityStore store;

    json config = {{"field", "value"}};
    auto out = procs["accumulator"]({{"value", 25.0}}, config, e, store);
    ASSERT(out["sum"] == 125.0);
    ASSERT(out["count"] == 5.0);
    ASSERT(out["average"] == 25.0);
}

// ── §16-§18 Access Control ──────────────────────────────────────

void test_access_policy() {
    AccessPolicy policy;
    policy.default_read = AccessLevel::DETAILED;
    policy.default_write = MutateScope::PERSISTENT;

    // Specific property overrides
    policy.property_access.push_back({"name", AccessLevel::SUMMARY, MutateScope::PERSISTENT});
    policy.property_access.push_back({"secret_key", AccessLevel::ADMIN, MutateScope::STRUCTURAL});

    ASSERT(policy.readLevelFor("name") == AccessLevel::SUMMARY);
    ASSERT(policy.readLevelFor("secret_key") == AccessLevel::ADMIN);
    ASSERT(policy.readLevelFor("other") == AccessLevel::DETAILED);  // default

    ASSERT(policy.writeScopeFor("secret_key") == MutateScope::STRUCTURAL);
}

void test_access_policy_json_roundtrip() {
    AccessPolicy policy;
    policy.default_read = AccessLevel::SUMMARY;
    policy.property_access.push_back({"permit", AccessLevel::FULL, MutateScope::PERSISTENT});

    json j = policy.toJson();
    auto restored = AccessPolicy::fromJson(j);
    ASSERT(restored.default_read == AccessLevel::SUMMARY);
    ASSERT(restored.property_access.size() == 1);
    ASSERT(restored.readLevelFor("permit") == AccessLevel::FULL);
}

void test_principal_grants() {
    Principal p;
    p.id = "user-01";
    p.grants.push_back({
        .target = "building",
        .target_type = Principal::TargetType::SCHEMA,
        .read_level = AccessLevel::SUMMARY,
        .write_scope = MutateScope::DENY,
        .expires_at = 0
    });
    p.grants.push_back({
        .target = "building-01",
        .target_type = Principal::TargetType::ENTITY,
        .read_level = AccessLevel::FULL,
        .write_scope = MutateScope::PERSISTENT,
        .expires_at = 0
    });

    // Schema-level grant
    ASSERT(p.resolveReadLevel("building-99", "building") == AccessLevel::SUMMARY);
    // Entity-specific grant overrides (picks best)
    ASSERT(p.resolveReadLevel("building-01", "building") == AccessLevel::FULL);
    // Write
    ASSERT(p.resolveWriteScope("building-01", "building") == MutateScope::PERSISTENT);
    ASSERT(p.resolveWriteScope("building-99", "building") == MutateScope::DENY);
}

// ── §19 WorldGraph Integration ──────────────────────────────────

void setupTestGraph(WorldGraph& wg) {
    Schema building_schema;
    building_schema.id = "building";
    building_schema.label = "Building";
    building_schema.traits = {"spatial", "container"};
    building_schema.allowed_children = {"floor"};
    PropertyDef name_pd;
    name_pd.name = "name";
    name_pd.type = ValueType::STRING;
    building_schema.properties.push_back(name_pd);
    wg.registerSchema(building_schema);

    Schema drone_schema;
    drone_schema.id = "drone";
    drone_schema.label = "Drone";
    drone_schema.traits = {"spatial", "mobile"};
    ChannelDef pos_ch;
    pos_ch.name = "position_in";
    pos_ch.direction = ChannelDirection::IN;
    drone_schema.channels.push_back(pos_ch);
    ChannelDef nav_ch;
    nav_ch.name = "nav_command";
    nav_ch.direction = ChannelDirection::OUT;
    drone_schema.channels.push_back(nav_ch);
    wg.registerSchema(drone_schema);
}

void test_world_graph_entity_lifecycle() {
    WorldGraph wg; setupTestGraph(wg);

    auto* b = wg.createEntity("b1", "building", "", {{"name", Value::string("HQ")}});
    ASSERT(b != nullptr);
    ASSERT(b->getProperty("name").str_val == "HQ");

    auto* d = wg.createEntity("d1", "drone");
    ASSERT(d != nullptr);
    ASSERT(d->channels.count("position_in") > 0);

    // Remove
    ASSERT(wg.removeEntity("d1"));
    ASSERT(wg.getEntity("d1") == nullptr);
}

void test_world_graph_push_channel_data() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("d1", "drone");

    // Push position data
    auto result = wg.pushChannelData("d1", "position_in",
        Value::jsonVal({{"position", {10.0, 20.0, 30.0}}, {"velocity", {1.0, 0.0, 0.0}}}));

    ASSERT(result.success);
    auto* d = wg.getEntity("d1");
    ASSERT(d->position.has_value());
    ASSERT(std::abs(d->position->x - 10.0f) < 0.01f);
    ASSERT(d->velocity.has_value());
}

void test_world_graph_push_channel_denied() {
    WorldGraph wg; setupTestGraph(wg);

    // Set access policy on drone schema that requires ADMIN to push
    Schema drone_schema = *wg.getSchema("drone");
    drone_schema.access_policy_json = {
        {"channel_access", {{{"channel", "position_in"}, {"min_push", "admin"}}}},
        {"default_channel_push", "admin"}
    };
    wg.schemas.update(drone_schema);

    wg.createEntity("d1", "drone");

    // Add a low-level principal
    Principal viewer;
    viewer.id = "viewer-01";
    viewer.grants.push_back({
        .target = "*",
        .target_type = Principal::TargetType::GLOBAL,
        .read_level = AccessLevel::SUMMARY,
        .write_scope = MutateScope::DENY,
        .expires_at = 0
    });
    wg.addPrincipal(viewer);

    // Push as viewer — should fail
    auto result = wg.pushChannelData("d1", "position_in", Value::number(1.0), "viewer-01");
    ASSERT(!result.success);
    ASSERT(result.error.find("access denied") != std::string::npos);
}

void test_world_graph_spatial_trigger() {
    WorldGraph wg; setupTestGraph(wg);

    // Create building with position and bounds
    wg.createEntity("b1", "building", "", {{"name", Value::string("Tower")}});
    auto* b = wg.getEntity("b1");
    b->position = Vec3f{100, 0, 0};
    b->bounds = AABB3f{};
    b->bounds->expand({80, -20, -20});
    b->bounds->expand({120, 20, 20});
    wg.spatial_index.update("b1", *b->position);

    // Create drone
    wg.createEntity("d1", "drone");

    // Add spatial trigger: drone near building
    SpatialTrigger trigger;
    trigger.id = "drone_collision";
    trigger.type = SpatialTriggerType::PROXIMITY;
    trigger.source_schema = "drone";
    trigger.target_schema = "building";
    trigger.threshold = 30.0f;
    trigger.output_channel = "nav_command";
    trigger.include_target_props = {"name"};
    wg.spatial_triggers.push_back(trigger);

    // Push drone position close to building
    auto result = wg.pushChannelData("d1", "position_in", Value::vec3(85, 0, 0));
    ASSERT(result.success);

    // Check that context push was generated
    ASSERT(!result.context_pushes.empty());
    ASSERT(result.context_pushes[0].matches.size() == 1);
    auto& match = result.context_pushes[0].matches[0];
    ASSERT(match.target_entity_id == "b1");
    ASSERT(match.distance < 30.0f);
    ASSERT(match.target_props.count("name") > 0);
}

void test_world_graph_drain_outputs() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("d1", "drone");

    auto* d = wg.getEntity("d1");
    d->pushOutput("nav_command", Value::string("hover"));
    d->pushOutput("warning", Value::string("low_battery"));

    auto outputs = wg.drainOutputs("d1");
    ASSERT(outputs.size() == 2);
    ASSERT(outputs[0].first == "nav_command");

    // Queue should be empty after drain
    auto outputs2 = wg.drainOutputs("d1");
    ASSERT(outputs2.empty());
}

// ── §16-§18 Access Control Integration ──────────────────────────

void test_world_graph_filter_entity_for_access() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("b1", "building", "", {
        {"name", Value::string("HQ")},
        {"secret_code", Value::string("xyz123")}
    });

    // Set access policy: name is SUMMARY, secret_code is FULL
    Schema s = *wg.getSchema("building");
    s.access_policy_json = {
        {"property_access", {
            {{"property", "name"}, {"min_read", "summary"}},
            {{"property", "secret_code"}, {"min_read", "full"}}
        }},
        {"default_read", "detailed"}
    };
    wg.schemas.update(s);

    auto* b = wg.getEntity("b1");

    // SUMMARY level: should see name but not secret_code
    auto summary = wg.filterEntityForAccess(*b, AccessLevel::SUMMARY);
    ASSERT(summary.contains("properties"));
    ASSERT(summary["properties"].contains("name"));
    ASSERT(!summary["properties"].contains("secret_code"));

    // FULL level: should see both
    auto full = wg.filterEntityForAccess(*b, AccessLevel::FULL);
    ASSERT(full["properties"].contains("name"));
    ASSERT(full["properties"].contains("secret_code"));

    // METADATA level: no properties
    auto meta = wg.filterEntityForAccess(*b, AccessLevel::METADATA);
    ASSERT(!meta.contains("properties"));
    ASSERT(meta.contains("id"));
}

void test_world_graph_set_property_access_checked() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("b1", "building", "", {{"name", Value::string("HQ")}});

    // Principal with PERSISTENT write
    Principal admin;
    admin.id = "admin-01";
    admin.grants.push_back({
        .target = "*",
        .target_type = Principal::TargetType::GLOBAL,
        .read_level = AccessLevel::ADMIN,
        .write_scope = MutateScope::PERSISTENT,
        .expires_at = 0
    });
    wg.addPrincipal(admin);

    // Principal with no write
    Principal viewer;
    viewer.id = "viewer-01";
    viewer.grants.push_back({
        .target = "*",
        .target_type = Principal::TargetType::GLOBAL,
        .read_level = AccessLevel::SUMMARY,
        .write_scope = MutateScope::DENY,
        .expires_at = 0
    });
    wg.addPrincipal(viewer);

    // Admin can write
    auto r1 = wg.setPropertyAs("admin-01", "b1", "name", Value::string("New HQ"));
    ASSERT(r1.success);
    ASSERT(wg.getEntity("b1")->getProperty("name").str_val == "New HQ");

    // Viewer cannot write
    auto r2 = wg.setPropertyAs("viewer-01", "b1", "name", Value::string("Hacked"));
    ASSERT(!r2.success);
    ASSERT(wg.getEntity("b1")->getProperty("name").str_val == "New HQ");  // unchanged
}

void test_ephemeral_mutation() {
    WorldGraph wg; setupTestGraph(wg);

    Schema light_schema;
    light_schema.id = "light";
    light_schema.traits = {"spatial"};
    PropertyDef state_pd;
    state_pd.name = "state";
    state_pd.type = ValueType::STRING;
    state_pd.default_value = Value::string("off");
    light_schema.properties.push_back(state_pd);
    wg.registerSchema(light_schema);

    wg.createEntity("light-01", "light");
    ASSERT(wg.getEntity("light-01")->getProperty("state").str_val == "off");

    // Set ephemeral mutation with 100ms TTL
    auto r = wg.setPropertyEphemeral("", "light-01", "state", Value::string("on"), 100);
    ASSERT(r.success);
    ASSERT(wg.getEntity("light-01")->getProperty("state").str_val == "on");
    ASSERT(wg.ephemeral_mutations.size() == 1);
    ASSERT(!wg.ephemeral_mutations[0].reverted);
}

// ── §20-§22 Intents, Matching, Contracts ────────────────────────

void test_intent_creation() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("b1", "building");

    auto id = wg.createIntent("b1", "painting_service", Intent::NEED,
                               json::object(), {{"max_rate", 60}, {"rooms", 2}});
    ASSERT(!id.empty());

    auto* intent = wg.getIntent(id);
    ASSERT(intent != nullptr);
    ASSERT(intent->direction == Intent::NEED);
    ASSERT(intent->resource_type == "painting_service");
    ASSERT(intent->isActive());

    auto intents = wg.getIntentsForEntity("b1");
    ASSERT(intents.size() == 1);
}

void test_intent_cancel() {
    WorldGraph wg; setupTestGraph(wg);
    wg.createEntity("b1", "building");

    auto id = wg.createIntent("b1", "taxi_ride", Intent::NEED);
    wg.cancelIntent(id);

    auto* intent = wg.getIntent(id);
    ASSERT(intent->status == "cancelled");
    ASSERT(!intent->isActive());
}

void test_matching_basic() {
    WorldGraph wg;

    Schema painter_schema;
    painter_schema.id = "painter";
    painter_schema.traits = {"spatial"};
    wg.registerSchema(painter_schema);

    Schema homeowner_schema;
    homeowner_schema.id = "homeowner";
    homeowner_schema.traits = {"spatial"};
    wg.registerSchema(homeowner_schema);

    wg.createEntity("painter-01", "painter");
    wg.createEntity("homeowner-01", "homeowner");

    // Define match rule
    MatchRule rule;
    rule.id = "painting_match";
    rule.resource_type = "painting_service";
    rule.field_comparisons.push_back({"rate", "max_rate", "<="});
    rule.auto_contract = true;
    wg.addMatchRule(rule);

    // Create intents
    wg.createIntent("painter-01", "painting_service", Intent::OFFER,
                     {{"rate", 45}, {"skill", "interior"}});
    wg.createIntent("homeowner-01", "painting_service", Intent::NEED,
                     json::object(), {{"max_rate", 60}, {"rooms", 2}});

    // Run matching
    auto matches = wg.runMatching("painting_service");
    ASSERT(matches.size() == 1);

    // Contract should have been auto-formed
    ASSERT(!wg.contracts.empty());
    auto& contract = wg.contracts.begin()->second;
    ASSERT(contract.party_ids.size() == 2);
    ASSERT(contract.status == "active");
    ASSERT(contract.terms.contains("offer_rate"));
    ASSERT(contract.terms["offer_rate"] == 45);
}

void test_matching_incompatible() {
    WorldGraph wg;

    Schema s;
    s.id = "entity";
    wg.registerSchema(s);
    wg.createEntity("e1", "entity");
    wg.createEntity("e2", "entity");

    MatchRule rule;
    rule.id = "r1";
    rule.resource_type = "service";
    rule.field_comparisons.push_back({"rate", "max_rate", "<="});
    rule.auto_contract = false;
    wg.addMatchRule(rule);

    // Offer rate too high
    wg.createIntent("e1", "service", Intent::OFFER, {{"rate", 100}});
    wg.createIntent("e2", "service", Intent::NEED, json::object(), {{"max_rate", 50}});

    auto matches = wg.runMatching("service");
    ASSERT(matches.empty());  // rate 100 > max_rate 50
}

void test_matching_spatial_preference() {
    WorldGraph wg;

    Schema s;
    s.id = "taxi";
    s.traits = {"spatial", "mobile"};
    wg.registerSchema(s);

    Schema p;
    p.id = "person";
    p.traits = {"spatial"};
    wg.registerSchema(p);

    // Two taxis at different distances
    wg.createEntity("taxi-01", "taxi");
    wg.getEntity("taxi-01")->position = Vec3f{0, 0, 0};

    wg.createEntity("taxi-02", "taxi");
    wg.getEntity("taxi-02")->position = Vec3f{100, 0, 0};

    wg.createEntity("person-01", "person");
    wg.getEntity("person-01")->position = Vec3f{5, 0, 0};

    MatchRule rule;
    rule.id = "taxi_match";
    rule.resource_type = "taxi_ride";
    rule.spatial_preference = true;
    rule.auto_contract = false;
    wg.addMatchRule(rule);

    wg.createIntent("taxi-01", "taxi_ride", Intent::OFFER, {{"available", true}});
    wg.createIntent("taxi-02", "taxi_ride", Intent::OFFER, {{"available", true}});
    wg.createIntent("person-01", "taxi_ride", Intent::NEED, json::object(), {{"seats", 1}});

    auto matches = wg.runMatching("taxi_ride");
    ASSERT(matches.size() == 2);
    // First match should be closer taxi (taxi-01 is 5m away, taxi-02 is 95m)
    ASSERT(matches[0].offer_intent_id != matches[1].offer_intent_id);
    ASSERT(matches[0].distance < matches[1].distance);
}

void test_contract_lifecycle() {
    WorldGraph wg;

    Schema s;
    s.id = "entity";
    wg.registerSchema(s);
    wg.createEntity("e1", "entity");
    wg.createEntity("e2", "entity");

    MatchRule rule;
    rule.id = "r1";
    rule.resource_type = "service";
    rule.auto_contract = true;
    wg.addMatchRule(rule);

    wg.createIntent("e1", "service", Intent::OFFER, {{"type", "cleaning"}});
    wg.createIntent("e2", "service", Intent::NEED, json::object(), {{"type", "cleaning"}});

    wg.runMatching("service");
    ASSERT(wg.contracts.size() == 1);

    auto& contract = wg.contracts.begin()->second;
    std::string cid = contract.id;
    ASSERT(contract.status == "active");

    // Check relations were created
    auto rels = wg.relations.getRelations(cid, "bound_by");
    ASSERT(rels.size() == 2);

    // Fulfill the contract
    wg.updateContractStatus(cid, "fulfilled");
    ASSERT(wg.contracts[cid].status == "fulfilled");

    // Check output notifications were sent to parties
    auto o1 = wg.drainOutputs("e1");
    bool found_contract_event = false;
    for (auto& [ch, val] : o1) {
        if (ch == "contract") found_contract_event = true;
    }
    ASSERT(found_contract_event);
}

// ── §23 Workflows ───────────────────────────────────────────────

void test_workflow_def() {
    WorkflowDef def;
    def.id = "taxi_ride";
    def.label = "Taxi Ride";
    def.initial_step_id = "request";
    def.terminal_step_id = "completed";

    WorkflowStep s1;
    s1.id = "request";
    s1.label = "Request";
    s1.transitions.push_back({"", "dispatched", "taxi.matched"});
    def.steps.push_back(s1);

    WorkflowStep s2;
    s2.id = "dispatched";
    s2.label = "Dispatched";
    s2.transitions.push_back({"", "completed", "ride.done"});
    def.steps.push_back(s2);

    WorkflowStep s3;
    s3.id = "completed";
    s3.label = "Completed";
    def.steps.push_back(s3);

    ASSERT(def.findStep("request") != nullptr);
    ASSERT(def.findStep("nonexistent") == nullptr);

    // JSON roundtrip
    json j = def.toJson();
    auto restored = WorkflowDef::fromJson(j);
    ASSERT(restored.id == "taxi_ride");
    ASSERT(restored.steps.size() == 3);
    ASSERT(restored.initial_step_id == "request");
}

void test_workflow_execution() {
    WorldGraph wg;

    Schema s;
    s.id = "entity";
    wg.registerSchema(s);
    wg.createEntity("e1", "entity");
    wg.createEntity("e2", "entity");

    // Define workflow: step_a → step_b → done
    WorkflowDef def;
    def.id = "simple_flow";
    def.initial_step_id = "step_a";
    def.terminal_step_id = "done";

    WorkflowStep sa;
    sa.id = "step_a";
    sa.transitions.push_back({"", "step_b", "go"});  // event-triggered
    def.steps.push_back(sa);

    WorkflowStep sb;
    sb.id = "step_b";
    sb.transitions.push_back({"", "done", "finish"});
    def.steps.push_back(sb);

    WorkflowStep sc;
    sc.id = "done";
    def.steps.push_back(sc);

    wg.addWorkflowDef(def);

    // Start workflow
    auto wfid = wg.startWorkflow("simple_flow", "", {"e1", "e2"});
    ASSERT(!wfid.empty());

    auto* wi = wg.getWorkflowInstance(wfid);
    ASSERT(wi->status == "running");
    ASSERT(wi->current_step_id == "step_a");

    // Advance with event
    ASSERT(wg.advanceWorkflow(wfid, "go"));
    ASSERT(wi->current_step_id == "step_b");

    // Wrong event — should not advance
    ASSERT(!wg.advanceWorkflow(wfid, "wrong_event"));
    ASSERT(wi->current_step_id == "step_b");

    // Advance to terminal
    ASSERT(wg.advanceWorkflow(wfid, "finish"));
    ASSERT(wi->current_step_id == "done");
    ASSERT(wi->status == "completed");
}

void test_workflow_with_contract() {
    WorldGraph wg;

    Schema s;
    s.id = "entity";
    wg.registerSchema(s);
    wg.createEntity("seller", "entity");
    wg.createEntity("buyer", "entity");

    // Simple 2-step workflow
    WorkflowDef def;
    def.id = "trade_flow";
    def.initial_step_id = "pending";
    def.terminal_step_id = "complete";

    WorkflowStep sp;
    sp.id = "pending";
    sp.transitions.push_back({"", "complete", "payment_received"});
    def.steps.push_back(sp);

    WorkflowStep sc;
    sc.id = "complete";
    def.steps.push_back(sc);

    wg.addWorkflowDef(def);

    // Match rule with workflow
    MatchRule rule;
    rule.id = "trade";
    rule.resource_type = "goods";
    rule.auto_contract = true;
    rule.workflow_def_id = "trade_flow";
    wg.addMatchRule(rule);

    wg.createIntent("seller", "goods", Intent::OFFER, {{"item", "widget"}});
    wg.createIntent("buyer", "goods", Intent::NEED, json::object(), {{"item", "widget"}});

    wg.runMatching("goods");

    // Contract should exist with a workflow
    ASSERT(wg.contracts.size() == 1);
    auto& contract = wg.contracts.begin()->second;
    ASSERT(!contract.workflow_instance_id.empty());

    auto* wi = wg.getWorkflowInstance(contract.workflow_instance_id);
    ASSERT(wi != nullptr);
    ASSERT(wi->status == "running");

    // Advance workflow to completion
    wg.advanceWorkflow(wi->id, "payment_received");
    ASSERT(wi->status == "completed");

    // Contract should now be fulfilled
    ASSERT(contract.status == "fulfilled");
}

// ── §24 Flow Graph ──────────────────────────────────────────────

void test_dijkstra_shortest_path() {
    RelationIndex rels;
    // A → B (dist 1), B → C (dist 2), A → C (dist 10)
    Relation r1;
    r1.type = "road"; r1.source_id = "A"; r1.target_id = "B";
    r1.properties["distance"] = Value::number(1.0);
    rels.add(r1);

    Relation r2;
    r2.type = "road"; r2.source_id = "B"; r2.target_id = "C";
    r2.properties["distance"] = Value::number(2.0);
    rels.add(r2);

    Relation r3;
    r3.type = "road"; r3.source_id = "A"; r3.target_id = "C";
    r3.properties["distance"] = Value::number(10.0);
    rels.add(r3);

    auto path = dijkstraPath(rels, "A", "C", "road", "distance");
    ASSERT(path.size() == 3);
    ASSERT(path[0] == "A");
    ASSERT(path[1] == "B");
    ASSERT(path[2] == "C");  // A→B→C is shorter than A→C direct
}

void test_bfs_reachable() {
    RelationIndex rels;
    rels.add({.type = "pipe", .source_id = "A", .target_id = "B"});
    rels.add({.type = "pipe", .source_id = "B", .target_id = "C"});
    rels.add({.type = "pipe", .source_id = "C", .target_id = "D"});
    rels.add({.type = "pipe", .source_id = "X", .target_id = "Y"});  // disconnected

    auto all = bfsReachable(rels, "A", "pipe");
    ASSERT(all.size() == 3);  // B, C, D

    auto limited = bfsReachable(rels, "A", "pipe", 1);
    ASSERT(limited.size() == 1);  // only B (depth 1)
}

void test_extract_flow_graph() {
    RelationIndex rels;
    Relation r;
    r.type = "power_line"; r.source_id = "solar"; r.target_id = "grid";
    r.properties["capacity"] = Value::number(5.0);
    r.properties["flow"] = Value::number(3.2);
    rels.add(r);

    auto graph = extractFlowGraph(rels, "power_line", {"capacity", "flow"});
    ASSERT(graph["nodes"].size() == 2);
    ASSERT(graph["edges"].size() == 1);
    ASSERT(graph["edges"][0].contains("capacity"));
}

// ── §19 WorldGraph Serialization ────────────────────────────────

void test_world_graph_serialization() {
    WorldGraph wg;

    Schema s;
    s.id = "thing";
    s.traits = {"spatial"};
    PropertyDef pd;
    pd.name = "value";
    pd.type = ValueType::NUMBER;
    s.properties.push_back(pd);
    ChannelDef cd;
    cd.name = "data_in";
    cd.direction = ChannelDirection::IN;
    s.channels.push_back(cd);
    wg.registerSchema(s);

    wg.createEntity("t1", "thing", "", {{"value", Value::number(42)}}, "admin");

    Principal p;
    p.id = "admin";
    p.label = "Admin";
    p.grants.push_back({.target = "*", .target_type = Principal::TargetType::GLOBAL,
                         .read_level = AccessLevel::ADMIN, .write_scope = MutateScope::STRUCTURAL});
    wg.addPrincipal(p);

    wg.createIntent("t1", "resource", Intent::OFFER, {{"qty", 10}});

    MatchRule mr;
    mr.id = "r1";
    mr.resource_type = "resource";
    wg.addMatchRule(mr);

    WorkflowDef wd;
    wd.id = "flow1";
    wd.initial_step_id = "start";
    wd.terminal_step_id = "end";
    WorkflowStep ws;
    ws.id = "start";
    wd.steps.push_back(ws);
    wg.addWorkflowDef(wd);

    // Serialize
    json j = wg.toJson();

    // Deserialize into new graph
    WorldGraph wg2;
    wg2.fromJson(j);

    ASSERT(wg2.getSchema("thing") != nullptr);
    ASSERT(wg2.getEntity("t1") != nullptr);
    ASSERT(wg2.getEntity("t1")->getProperty("value").num_val == 42);
    ASSERT(wg2.getEntity("t1")->owner_principal == "admin");
    ASSERT(wg2.getPrincipal("admin") != nullptr);
    ASSERT(wg2.intents.size() == 1);
    ASSERT(wg2.match_rules.count("resource") > 0);
    ASSERT(wg2.workflow_defs.count("flow1") > 0);
}

// ── Field Comparison Tests ──────────────────────────────────────

void test_field_comparison_operators() {
    FieldComparison eq{"a", "b", "=="};
    ASSERT(eq.evaluate({{"a", 5}}, {{"b", 5}}));
    ASSERT(!eq.evaluate({{"a", 5}}, {{"b", 6}}));

    FieldComparison lte{"price", "max_price", "<="};
    ASSERT(lte.evaluate({{"price", 45}}, {{"max_price", 60}}));
    ASSERT(!lte.evaluate({{"price", 100}}, {{"max_price", 60}}));

    FieldComparison in_op{"type", "accepted_types", "in"};
    ASSERT(in_op.evaluate({{"type", "interior"}}, {{"accepted_types", {"interior", "exterior"}}}));
    ASSERT(!in_op.evaluate({{"type", "roof"}}, {{"accepted_types", {"interior", "exterior"}}}));
}

// ── Route Optimizer Builtin ─────────────────────────────────────

void test_route_optimizer_builtin() {
    auto& procs = builtinProcessors();
    EntityStore store;

    Schema s;
    s.id = "stop";
    SchemaRegistry reg;
    reg.add(s);

    store.create("origin", "stop", "", s);
    store.get("origin")->position = Vec3f{0, 0, 0};
    store.create("stop1", "stop", "", s);
    store.get("stop1")->position = Vec3f{10, 0, 0};
    store.create("stop2", "stop", "", s);
    store.get("stop2")->position = Vec3f{5, 0, 0};

    Entity dummy;
    json input = {{"origin", "origin"}, {"destinations", {"stop1", "stop2"}},
                  {"relation_type", "road"}, {"weight_field", "distance"}};

    auto result = procs["route_optimizer"](input, {}, dummy, store);
    ASSERT(result.contains("route"));
    ASSERT(result["route"].size() == 3);  // origin + 2 stops
    // Nearest neighbor: origin(0,0,0) → stop2(5,0,0) → stop1(10,0,0)
    ASSERT(result["route"][0] == "origin");
    ASSERT(result["route"][1] == "stop2");
    ASSERT(result["route"][2] == "stop1");
}

// ── Main ────────────────────────────────────────────────────────

int main() {
    std::cout << "\n═══ Surds World Model Tests ═══\n\n";

    std::cout << "§1 Value System:\n";
    TEST(value_types);
    TEST(value_json_roundtrip);

    std::cout << "\n§2 Property Constraints:\n";
    TEST(property_validation);
    TEST(property_enum_constraint);

    std::cout << "\n§3 Schema & Registry:\n";
    TEST(schema_registry);
    TEST(schema_json_roundtrip);

    std::cout << "\n§4 Entity & EntityStore:\n";
    TEST(entity_store_crud);
    TEST(entity_parent_child);
    TEST(entity_output_queue);

    std::cout << "\n§5 Spatial Index:\n";
    TEST(spatial_index_radius_query);
    TEST(spatial_index_move);

    std::cout << "\n§6-§8 Dataflow Graph:\n";
    TEST(dataflow_graph_topo_sort);
    TEST(dataflow_cycle_detection);

    std::cout << "\n§9 Event System:\n";
    TEST(event_bus);
    TEST(event_wildcard);

    std::cout << "\n§10 Relations:\n";
    TEST(relations);
    TEST(relation_remove);

    std::cout << "\n§12 Mutation Log:\n";
    TEST(mutation_log);

    std::cout << "\n§13 Built-in Processors:\n";
    TEST(builtin_passthrough);
    TEST(builtin_threshold);
    TEST(builtin_accumulator);

    std::cout << "\n§16-§18 Access Control:\n";
    TEST(access_policy);
    TEST(access_policy_json_roundtrip);
    TEST(principal_grants);

    std::cout << "\n§19 WorldGraph Integration:\n";
    TEST(world_graph_entity_lifecycle);
    TEST(world_graph_push_channel_data);
    TEST(world_graph_push_channel_denied);
    TEST(world_graph_spatial_trigger);
    TEST(world_graph_drain_outputs);
    TEST(world_graph_filter_entity_for_access);
    TEST(world_graph_set_property_access_checked);
    TEST(ephemeral_mutation);

    std::cout << "\n§20-§22 Intents, Matching, Contracts:\n";
    TEST(intent_creation);
    TEST(intent_cancel);
    TEST(field_comparison_operators);
    TEST(matching_basic);
    TEST(matching_incompatible);
    TEST(matching_spatial_preference);
    TEST(contract_lifecycle);

    std::cout << "\n§23 Workflows:\n";
    TEST(workflow_def);
    TEST(workflow_execution);
    TEST(workflow_with_contract);

    std::cout << "\n§24 Flow Graph:\n";
    TEST(dijkstra_shortest_path);
    TEST(bfs_reachable);
    TEST(extract_flow_graph);
    TEST(route_optimizer_builtin);

    std::cout << "\n§19 Serialization:\n";
    TEST(world_graph_serialization);

    std::cout << "\n═══════════════════════════════\n";
    std::cout << "Passed: " << tests_passed << "\n";
    std::cout << "Failed: " << tests_failed << "\n";
    std::cout << "Total:  " << tests_passed + tests_failed << "\n";
    std::cout << "═══════════════════════════════\n\n";

    return tests_failed > 0 ? 1 : 0;
}
