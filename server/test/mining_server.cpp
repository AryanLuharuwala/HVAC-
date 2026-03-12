// ════════════════════════════════════════════════════════════════════════════════
// SURDS — Mining Scenario Server
// ════════════════════════════════════════════════════════════════════════════════
//
// Demonstrates the world model engine (§1-§24) running a complete mining
// operation: seams, excavators, conveyors, crushers, stockpiles, trucks,
// factories, industry — all wired through entities, relations, intents,
// contracts, workflows, and flow graphs.
//
// The C++ WorldGraph is the single source of truth. The HTML GUI just
// renders wg.toJson(). No logic in the browser.
//
// Build:
//   g++ -std=c++17 -O2 -o mining_server mining_server.cpp \
//       -I../deps/crow/include -I../deps/asio/include \
//       -DASIO_STANDALONE -DCROW_USE_ASIO -lpthread
//
// Run:
//   ./mining_server
//   open http://localhost:9090

#include "../world_model.cpp"
#include <iostream>

#define CROW_MAIN
#ifndef ASIO_STANDALONE
#define ASIO_STANDALONE
#endif
#include <crow.h>
#include <thread>
#include <atomic>
#include <fstream>
#include <sstream>

// ── Helper: read file to string ──────────────────────────────────────────────

static std::string readFile(const std::string& path) {
    std::ifstream f(path);
    if (!f.is_open()) return "<!-- file not found: " + path + " -->";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// ── Schema Definitions ──────────────────────────────────────────────────────

static Schema makeSchema(const std::string& id, const std::string& label,
                          std::vector<std::string> traits,
                          std::vector<std::pair<std::string, ValueType>> props,
                          std::vector<std::pair<std::string, ChannelDirection>> chans = {}) {
    Schema s;
    s.id = id;
    s.label = label;
    s.traits = traits;
    for (auto& [name, type] : props) {
        PropertyDef pd;
        pd.name = name;
        pd.type = type;
        s.properties.push_back(pd);
    }
    for (auto& [name, dir] : chans) {
        ChannelDef cd;
        cd.name = name;
        cd.direction = dir;
        s.channels.push_back(cd);
    }
    return s;
}

// ── Setup the complete mining scene ─────────────────────────────────────────

void setupMiningScene(WorldGraph& wg) {

    // ── Schemas ──────────────────────────────────────────────────────────

    wg.registerSchema(makeSchema("seam", "Mineral Seam", {"spatial"}, {
        {"mineral_type", ValueType::STRING},
        {"total_tonnes", ValueType::NUMBER},
        {"remaining_tonnes", ValueType::NUMBER}
    }));

    wg.registerSchema(makeSchema("excavator", "Excavator", {"spatial", "mobile"}, {
        {"extraction_rate_tph", ValueType::NUMBER},
        {"status", ValueType::STRING},
        {"current_load", ValueType::NUMBER},
        {"capacity", ValueType::NUMBER},
        {"target_seam", ValueType::STRING}
    }, {
        {"material_out", ChannelDirection::OUT}
    }));

    wg.registerSchema(makeSchema("conveyor_belt", "Conveyor Belt", {"spatial"}, {
        {"speed_mps", ValueType::NUMBER},
        {"length_m", ValueType::NUMBER},
        {"capacity_tonnes", ValueType::NUMBER},
        {"current_load", ValueType::NUMBER},
        {"transit_progress", ValueType::NUMBER}
    }, {
        {"material_in", ChannelDirection::IN},
        {"material_out", ChannelDirection::OUT}
    }));

    wg.registerSchema(makeSchema("crusher", "Crusher", {"spatial"}, {
        {"input_rate_tph", ValueType::NUMBER},
        {"waste_ratio", ValueType::NUMBER},
        {"status", ValueType::STRING},
        {"processed_total", ValueType::NUMBER}
    }, {
        {"material_in", ChannelDirection::IN},
        {"ore_out", ChannelDirection::OUT},
        {"waste_out", ChannelDirection::OUT}
    }));

    wg.registerSchema(makeSchema("stockpile", "Stockpile", {"spatial"}, {
        {"material_type", ValueType::STRING},
        {"tonnes", ValueType::NUMBER},
        {"max_tonnes", ValueType::NUMBER}
    }));

    wg.registerSchema(makeSchema("truck", "Haul Truck", {"spatial", "mobile"}, {
        {"capacity_tonnes", ValueType::NUMBER},
        {"current_load", ValueType::NUMBER},
        {"status", ValueType::STRING},
        {"speed_mps", ValueType::NUMBER},
        {"route_progress", ValueType::NUMBER},
        {"material_type", ValueType::STRING}
    }));

    wg.registerSchema(makeSchema("factory", "Factory", {"spatial"}, {
        {"process_type", ValueType::STRING},
        {"input_rate_tph", ValueType::NUMBER},
        {"output_rate_tph", ValueType::NUMBER},
        {"status", ValueType::STRING},
        {"input_buffer", ValueType::NUMBER},
        {"output_buffer", ValueType::NUMBER},
        {"processed_total", ValueType::NUMBER}
    }));

    wg.registerSchema(makeSchema("industry", "Industry Consumer", {"spatial"}, {
        {"demand_type", ValueType::STRING},
        {"demand_rate_tph", ValueType::NUMBER},
        {"received_total", ValueType::NUMBER}
    }));

    wg.registerSchema(makeSchema("waste_dump", "Waste Dump", {"spatial"}, {
        {"tonnes", ValueType::NUMBER},
        {"max_tonnes", ValueType::NUMBER}
    }));

    // ── Entities ─────────────────────────────────────────────────────────

    // Underground seams
    auto* sc = wg.createEntity("seam-coal", "seam", "", {
        {"mineral_type", Value::string("coal")},
        {"total_tonnes", Value::number(50000)},
        {"remaining_tonnes", Value::number(50000)}
    });
    sc->position = Vec3f{-200, -60, 0};

    auto* si = wg.createEntity("seam-iron", "seam", "", {
        {"mineral_type", Value::string("iron")},
        {"total_tonnes", Value::number(30000)},
        {"remaining_tonnes", Value::number(30000)}
    });
    si->position = Vec3f{200, -60, 0};

    // Excavators
    auto* ex1 = wg.createEntity("excavator-01", "excavator", "", {
        {"extraction_rate_tph", Value::number(200)},
        {"status", Value::string("extracting")},
        {"current_load", Value::number(0)},
        {"capacity", Value::number(50)},
        {"target_seam", Value::string("seam-coal")}
    });
    ex1->position = Vec3f{-180, -55, 0};

    auto* ex2 = wg.createEntity("excavator-02", "excavator", "", {
        {"extraction_rate_tph", Value::number(150)},
        {"status", Value::string("extracting")},
        {"current_load", Value::number(0)},
        {"capacity", Value::number(50)},
        {"target_seam", Value::string("seam-iron")}
    });
    ex2->position = Vec3f{220, -55, 0};

    // Conveyors
    // Belt length 600m at 2 m/s = 300 simulated seconds = ~5 real ticks to traverse
    auto* cv1 = wg.createEntity("conveyor-01", "conveyor_belt", "", {
        {"speed_mps", Value::number(2.0)},
        {"length_m", Value::number(600)},
        {"capacity_tonnes", Value::number(80)},
        {"current_load", Value::number(0)},
        {"transit_progress", Value::number(0)}
    });
    cv1->position = Vec3f{-140, -30, 0};

    auto* cv2 = wg.createEntity("conveyor-02", "conveyor_belt", "", {
        {"speed_mps", Value::number(2.0)},
        {"length_m", Value::number(600)},
        {"capacity_tonnes", Value::number(80)},
        {"current_load", Value::number(0)},
        {"transit_progress", Value::number(0)}
    });
    cv2->position = Vec3f{260, -30, 0};

    // Crushers
    auto* cr1 = wg.createEntity("crusher-01", "crusher", "", {
        {"input_rate_tph", Value::number(300)},
        {"waste_ratio", Value::number(0.30)},
        {"status", Value::string("running")},
        {"processed_total", Value::number(0)}
    });
    cr1->position = Vec3f{-60, 0, 0};

    auto* cr2 = wg.createEntity("crusher-02", "crusher", "", {
        {"input_rate_tph", Value::number(250)},
        {"waste_ratio", Value::number(0.40)},
        {"status", Value::string("running")},
        {"processed_total", Value::number(0)}
    });
    cr2->position = Vec3f{320, 0, 0};

    // Stockpiles
    auto* sp1 = wg.createEntity("stockpile-coal-ore", "stockpile", "", {
        {"material_type", Value::string("coal_ore")},
        {"tonnes", Value::number(0)},
        {"max_tonnes", Value::number(5000)}
    });
    sp1->position = Vec3f{-20, 40, 0};

    auto* sp2 = wg.createEntity("stockpile-iron-ore", "stockpile", "", {
        {"material_type", Value::string("iron_ore")},
        {"tonnes", Value::number(0)},
        {"max_tonnes", Value::number(5000)}
    });
    sp2->position = Vec3f{360, 40, 0};

    // Waste dump
    auto* wd = wg.createEntity("waste-dump-01", "waste_dump", "", {
        {"tonnes", Value::number(0)},
        {"max_tonnes", Value::number(100000)}
    });
    wd->position = Vec3f{160, 60, 0};

    // Trucks
    auto* t1 = wg.createEntity("truck-01", "truck", "", {
        {"capacity_tonnes", Value::number(30)},
        {"current_load", Value::number(0)},
        {"status", Value::string("loading")},
        {"speed_mps", Value::number(8.0)},
        {"route_progress", Value::number(0)},
        {"material_type", Value::string("coal_ore")}
    });
    t1->position = Vec3f{-20, 40, 0};  // starts at coal stockpile

    auto* t2 = wg.createEntity("truck-02", "truck", "", {
        {"capacity_tonnes", Value::number(30)},
        {"current_load", Value::number(0)},
        {"status", Value::string("loading")},
        {"speed_mps", Value::number(8.0)},
        {"route_progress", Value::number(0)},
        {"material_type", Value::string("iron_ore")}
    });
    t2->position = Vec3f{360, 40, 0};  // starts at iron stockpile

    // Factory
    auto* fac = wg.createEntity("factory-smelter", "factory", "", {
        {"process_type", Value::string("smelting")},
        {"input_rate_tph", Value::number(100)},
        {"output_rate_tph", Value::number(60)},
        {"status", Value::string("running")},
        {"input_buffer", Value::number(0)},
        {"output_buffer", Value::number(0)},
        {"processed_total", Value::number(0)}
    });
    fac->position = Vec3f{160, 120, 0};

    // Industry
    auto* ind = wg.createEntity("industry-steelworks", "industry", "", {
        {"demand_type", Value::string("metal")},
        {"demand_rate_tph", Value::number(40)},
        {"received_total", Value::number(0)}
    });
    ind->position = Vec3f{160, 200, 0};

    // ── Relations — material flow chain ──────────────────────────────────

    auto addRel = [&](const std::string& type, const std::string& from,
                       const std::string& to, json props = {}) {
        Relation r;
        r.type = type;
        r.source_id = from;
        r.target_id = to;
        for (auto& [k, v] : props.items()) {
            if (v.is_number()) r.properties[k] = Value::number(v.get<double>());
            else if (v.is_string()) r.properties[k] = Value::string(v.get<std::string>());
        }
        wg.relations.add(r);
    };

    // Coal chain
    addRel("feeds_into", "seam-coal", "excavator-01");
    addRel("feeds_into", "excavator-01", "conveyor-01");
    addRel("feeds_into", "conveyor-01", "crusher-01");
    addRel("ore_output", "crusher-01", "stockpile-coal-ore");
    addRel("waste_output", "crusher-01", "waste-dump-01");

    // Iron chain
    addRel("feeds_into", "seam-iron", "excavator-02");
    addRel("feeds_into", "excavator-02", "conveyor-02");
    addRel("feeds_into", "conveyor-02", "crusher-02");
    addRel("ore_output", "crusher-02", "stockpile-iron-ore");
    addRel("waste_output", "crusher-02", "waste-dump-01");

    // Truck → Factory
    addRel("feeds_into", "stockpile-coal-ore", "truck-01");
    addRel("feeds_into", "truck-01", "factory-smelter");
    addRel("feeds_into", "stockpile-iron-ore", "truck-02");
    addRel("feeds_into", "truck-02", "factory-smelter");

    // Factory → Industry
    addRel("feeds_into", "factory-smelter", "industry-steelworks");

    // Road segments for truck routing
    addRel("road_segment", "stockpile-coal-ore", "factory-smelter", {{"distance", 180}});
    addRel("road_segment", "factory-smelter", "stockpile-coal-ore", {{"distance", 180}});
    addRel("road_segment", "stockpile-iron-ore", "factory-smelter", {{"distance", 220}});
    addRel("road_segment", "factory-smelter", "stockpile-iron-ore", {{"distance", 220}});

    // ── Intents ──────────────────────────────────────────────────────────

    // Excavators offer raw material
    wg.createIntent("excavator-01", "raw_material", Intent::OFFER,
                     {{"type", "coal"}, {"rate_tph", 200}});
    wg.createIntent("excavator-02", "raw_material", Intent::OFFER,
                     {{"type", "iron"}, {"rate_tph", 150}});

    // Crushers need raw material
    wg.createIntent("crusher-01", "raw_material", Intent::NEED,
                     json::object(), {{"type", "coal"}, {"max_rate_tph", 300}});
    wg.createIntent("crusher-02", "raw_material", Intent::NEED,
                     json::object(), {{"type", "iron"}, {"max_rate_tph", 250}});

    // Stockpiles offer ore
    wg.createIntent("stockpile-coal-ore", "ore", Intent::OFFER,
                     {{"type", "coal_ore"}});
    wg.createIntent("stockpile-iron-ore", "ore", Intent::OFFER,
                     {{"type", "iron_ore"}});

    // Factory needs ore, offers metal
    wg.createIntent("factory-smelter", "ore", Intent::NEED,
                     json::object(), {{"type", "coal_ore"}});
    wg.createIntent("factory-smelter", "metal", Intent::OFFER,
                     {{"type", "steel"}, {"rate_tph", 60}});

    // Industry needs metal
    wg.createIntent("industry-steelworks", "metal", Intent::NEED,
                     json::object(), {{"type", "steel"}, {"rate_tph", 40}});

    // ── Match Rules ──────────────────────────────────────────────────────

    MatchRule rawRule;
    rawRule.id = "raw_material_match";
    rawRule.resource_type = "raw_material";
    rawRule.field_comparisons.push_back({"type", "type", "=="});
    rawRule.field_comparisons.push_back({"rate_tph", "max_rate_tph", "<="});
    rawRule.auto_contract = true;
    rawRule.workflow_def_id = "extraction_flow";
    wg.addMatchRule(rawRule);

    MatchRule oreRule;
    oreRule.id = "ore_match";
    oreRule.resource_type = "ore";
    oreRule.field_comparisons.push_back({"type", "type", "=="});
    oreRule.auto_contract = true;
    oreRule.workflow_def_id = "haulage_flow";
    wg.addMatchRule(oreRule);

    MatchRule metalRule;
    metalRule.id = "metal_match";
    metalRule.resource_type = "metal";
    metalRule.field_comparisons.push_back({"type", "type", "=="});
    metalRule.auto_contract = true;
    metalRule.workflow_def_id = "processing_flow";
    wg.addMatchRule(metalRule);

    // ── Workflow Definitions ─────────────────────────────────────────────

    // Extraction workflow: extracting → conveying → crushing → stockpiled
    {
        WorkflowDef def;
        def.id = "extraction_flow";
        def.label = "Extraction Flow";
        def.initial_step_id = "extracting";
        def.terminal_step_id = "stockpiled";

        WorkflowStep s1; s1.id = "extracting"; s1.label = "Extracting from seam";
        s1.transitions.push_back({"", "conveying", "load_full"});
        def.steps.push_back(s1);

        WorkflowStep s2; s2.id = "conveying"; s2.label = "On conveyor belt";
        s2.transitions.push_back({"", "crushing", "conveyor_arrived"});
        def.steps.push_back(s2);

        WorkflowStep s3; s3.id = "crushing"; s3.label = "Crushing ore";
        s3.transitions.push_back({"", "stockpiled", "crushing_complete"});
        def.steps.push_back(s3);

        WorkflowStep s4; s4.id = "stockpiled"; s4.label = "Stockpiled";
        def.steps.push_back(s4);

        wg.addWorkflowDef(def);
    }

    // Haulage workflow: loading → in_transit → unloading → returning → idle
    {
        WorkflowDef def;
        def.id = "haulage_flow";
        def.label = "Truck Haulage";
        def.initial_step_id = "loading";
        def.terminal_step_id = "idle";

        WorkflowStep s1; s1.id = "loading"; s1.label = "Loading at stockpile";
        s1.transitions.push_back({"", "in_transit", "truck_loaded"});
        def.steps.push_back(s1);

        WorkflowStep s2; s2.id = "in_transit"; s2.label = "In transit to factory";
        s2.transitions.push_back({"", "unloading", "truck_arrived"});
        def.steps.push_back(s2);

        WorkflowStep s3; s3.id = "unloading"; s3.label = "Unloading at factory";
        s3.transitions.push_back({"", "returning", "truck_unloaded"});
        def.steps.push_back(s3);

        WorkflowStep s4; s4.id = "returning"; s4.label = "Returning empty";
        s4.transitions.push_back({"", "idle", "truck_returned"});
        def.steps.push_back(s4);

        WorkflowStep s5; s5.id = "idle"; s5.label = "Idle";
        def.steps.push_back(s5);

        wg.addWorkflowDef(def);
    }

    // Processing workflow: receiving → smelting → dispatching → done
    {
        WorkflowDef def;
        def.id = "processing_flow";
        def.label = "Factory Processing";
        def.initial_step_id = "receiving";
        def.terminal_step_id = "done";

        WorkflowStep s1; s1.id = "receiving"; s1.label = "Receiving ore";
        s1.transitions.push_back({"", "smelting", "batch_ready"});
        def.steps.push_back(s1);

        WorkflowStep s2; s2.id = "smelting"; s2.label = "Smelting";
        s2.transitions.push_back({"", "dispatching", "smelt_complete"});
        def.steps.push_back(s2);

        WorkflowStep s3; s3.id = "dispatching"; s3.label = "Dispatching metal";
        s3.transitions.push_back({"", "done", "dispatched"});
        def.steps.push_back(s3);

        WorkflowStep s4; s4.id = "done"; s4.label = "Complete";
        def.steps.push_back(s4);

        wg.addWorkflowDef(def);
    }

    // ── Run initial matching ─────────────────────────────────────────────
    wg.runMatchingAll();
}

// ── Simulation Tick ─────────────────────────────────────────────────────────
// All mutations go through WorldGraph methods — setPropertyAs, pushChannelData,
// advanceWorkflow, etc. The HTML just renders toJson().

static uint64_t tick_count = 0;

// Simulation time scale: each 0.5s real tick = 60 simulated seconds (2 min/s)
static constexpr double SIM_TIME_SCALE = 120.0;

void simulationTick(WorldGraph& wg, float dt) {
    std::lock_guard<std::mutex> lock(wg.mtx);
    tick_count++;
    double sim_dt = dt * SIM_TIME_SCALE;  // simulated seconds this tick

    // ── 1. Excavators extract from seams ─────────────────────────────

    for (auto& eid : {"excavator-01", "excavator-02"}) {
        auto* ex = wg.getEntity(eid);
        if (!ex) continue;

        std::string seam_id = ex->getProperty("target_seam").str_val;
        auto* seam = wg.getEntity(seam_id);
        if (!seam) continue;

        double remaining = seam->getProperty("remaining_tonnes").num_val;
        if (remaining <= 0) {
            ex->setProperty("status", Value::string("idle"));
            continue;
        }

        double rate = ex->getProperty("extraction_rate_tph").num_val;
        double capacity = ex->getProperty("capacity").num_val;
        double load = ex->getProperty("current_load").num_val;

        double extracted = std::min(rate * sim_dt / 3600.0, remaining);
        double new_load = load + extracted;

        seam->setProperty("remaining_tonnes", Value::number(remaining - extracted));
        ex->setProperty("current_load", Value::number(new_load));

        // When excavator is full, dump to conveyor
        if (new_load >= capacity) {
            ex->setProperty("current_load", Value::number(0));
            ex->setProperty("status", Value::string("dumping"));

            // Find connected conveyor
            auto targets = wg.relations.getRelations(eid, "feeds_into");
            for (auto* rel : targets) {
                auto* conv = wg.getEntity(rel->target_id);
                if (conv && conv->schema_id == "conveyor_belt") {
                    double conv_load = conv->getProperty("current_load").num_val;
                    conv->setProperty("current_load", Value::number(conv_load + new_load));
                }
            }

            // Advance extraction workflows
            for (auto& [wid, wi] : wg.workflow_instances) {
                if (wi.def_id == "extraction_flow" && wi.current_step_id == "extracting"
                    && wi.status == "running") {
                    // Check if this workflow's participants include this excavator
                    for (auto& pid : wi.participant_ids) {
                        if (pid == eid) {
                            wg.advanceWorkflow(wid, "load_full");
                            break;
                        }
                    }
                }
            }
        } else {
            ex->setProperty("status", Value::string("extracting"));
        }
    }

    // ── 2. Conveyors transport material ──────────────────────────────
    // Material deposited by excavator takes length/speed seconds to traverse.
    // transit_progress tracks how far the batch has traveled (0→1).
    // When progress >= 1.0, the load is dumped to the crusher.

    for (auto& cid : {"conveyor-01", "conveyor-02"}) {
        auto* conv = wg.getEntity(cid);
        if (!conv) continue;

        double load = conv->getProperty("current_load").num_val;
        if (load <= 0) continue;

        double speed = conv->getProperty("speed_mps").num_val;
        double length = conv->getProperty("length_m").num_val;
        double progress = conv->getProperty("transit_progress").num_val;

        // Advance material along the belt: progress += speed * dt / length
        double new_progress = progress + speed * sim_dt / length;
        conv->setProperty("transit_progress", Value::number(std::min(new_progress, 1.0)));

        // Material has reached the end → dump to crusher
        if (new_progress >= 1.0) {
            double transfer = load;
            conv->setProperty("current_load", Value::number(0));
            conv->setProperty("transit_progress", Value::number(0));

            // Push to crusher
            auto targets = wg.relations.getRelations(cid, "feeds_into");
            for (auto* rel : targets) {
                auto* crusher = wg.getEntity(rel->target_id);
                if (crusher && crusher->schema_id == "crusher") {
                    double pt = crusher->getProperty("processed_total").num_val;
                    crusher->setProperty("processed_total", Value::number(pt + transfer));

                    double waste_ratio = crusher->getProperty("waste_ratio").num_val;
                    double ore_out = transfer * (1.0 - waste_ratio);
                    double waste_out = transfer * waste_ratio;

                    // Push ore to stockpile
                    auto ore_targets = wg.relations.getRelations(rel->target_id, "ore_output");
                    for (auto* orel : ore_targets) {
                        auto* sp = wg.getEntity(orel->target_id);
                        if (sp) {
                            double cur = sp->getProperty("tonnes").num_val;
                            sp->setProperty("tonnes", Value::number(cur + ore_out));
                        }
                    }

                    // Push waste to dump
                    auto waste_targets = wg.relations.getRelations(rel->target_id, "waste_output");
                    for (auto* wrel : waste_targets) {
                        auto* wd = wg.getEntity(wrel->target_id);
                        if (wd) {
                            double cur = wd->getProperty("tonnes").num_val;
                            wd->setProperty("tonnes", Value::number(cur + waste_out));
                        }
                    }
                }
            }

            // Advance conveyor → crushing workflows
            for (auto& [wid, wi] : wg.workflow_instances) {
                if (wi.def_id == "extraction_flow" && wi.current_step_id == "conveying"
                    && wi.status == "running") {
                    wg.advanceWorkflow(wid, "conveyor_arrived");
                }
            }
            for (auto& [wid, wi] : wg.workflow_instances) {
                if (wi.def_id == "extraction_flow" && wi.current_step_id == "crushing"
                    && wi.status == "running") {
                    wg.advanceWorkflow(wid, "crushing_complete");
                }
            }
        }
    }

    // ── 3. Trucks haul material ──────────────────────────────────────

    for (auto& tid : {"truck-01", "truck-02"}) {
        auto* truck = wg.getEntity(tid);
        if (!truck) continue;

        std::string status = truck->getProperty("status").str_val;
        double load = truck->getProperty("current_load").num_val;
        double capacity = truck->getProperty("capacity_tonnes").num_val;
        double progress = truck->getProperty("route_progress").num_val;
        std::string mat_type = truck->getProperty("material_type").str_val;

        // Find source stockpile and destination factory
        std::string stockpile_id = (mat_type == "coal_ore") ? "stockpile-coal-ore" : "stockpile-iron-ore";
        std::string factory_id = "factory-smelter";

        auto* stockpile = wg.getEntity(stockpile_id);
        auto* factory = wg.getEntity(factory_id);
        if (!stockpile || !factory) continue;

        Vec3f sp_pos = stockpile->position.value_or(Vec3f{0,0,0});
        Vec3f fa_pos = factory->position.value_or(Vec3f{0,0,0});

        if (status == "loading") {
            double available = stockpile->getProperty("tonnes").num_val;
            double to_load = std::min(capacity - load, std::min(available, 5.0 * sim_dt));
            if (to_load > 0) {
                stockpile->setProperty("tonnes", Value::number(available - to_load));
                truck->setProperty("current_load", Value::number(load + to_load));
            }
            if (load + to_load >= capacity || (available <= to_load && load + to_load > 0)) {
                truck->setProperty("status", Value::string("in_transit"));
                truck->setProperty("route_progress", Value::number(0));

                // Advance haulage workflow
                for (auto& [wid, wi] : wg.workflow_instances) {
                    if (wi.def_id == "haulage_flow" && wi.current_step_id == "loading"
                        && wi.status == "running") {
                        wg.advanceWorkflow(wid, "truck_loaded");
                    }
                }
            }
        }
        else if (status == "in_transit") {
            double new_progress = progress + sim_dt * 0.005;  // trip duration
            truck->setProperty("route_progress", Value::number(std::min(new_progress, 1.0)));

            // Interpolate position
            float t_lerp = (float)std::min(new_progress, 1.0);
            truck->position = Vec3f{
                sp_pos.x + (fa_pos.x - sp_pos.x) * t_lerp,
                sp_pos.y + (fa_pos.y - sp_pos.y) * t_lerp,
                sp_pos.z + (fa_pos.z - sp_pos.z) * t_lerp
            };

            if (new_progress >= 1.0) {
                truck->setProperty("status", Value::string("unloading"));
                truck->position = fa_pos;

                for (auto& [wid, wi] : wg.workflow_instances) {
                    if (wi.def_id == "haulage_flow" && wi.current_step_id == "in_transit"
                        && wi.status == "running") {
                        wg.advanceWorkflow(wid, "truck_arrived");
                    }
                }
            }
        }
        else if (status == "unloading") {
            double buf = factory->getProperty("input_buffer").num_val;
            factory->setProperty("input_buffer", Value::number(buf + load));
            truck->setProperty("current_load", Value::number(0));
            truck->setProperty("status", Value::string("returning"));
            truck->setProperty("route_progress", Value::number(0));

            for (auto& [wid, wi] : wg.workflow_instances) {
                if (wi.def_id == "haulage_flow" && wi.current_step_id == "unloading"
                    && wi.status == "running") {
                    wg.advanceWorkflow(wid, "truck_unloaded");
                }
            }
        }
        else if (status == "returning") {
            double new_progress = progress + sim_dt * 0.008;  // faster when empty
            truck->setProperty("route_progress", Value::number(std::min(new_progress, 1.0)));

            float t_lerp = (float)std::min(new_progress, 1.0);
            truck->position = Vec3f{
                fa_pos.x + (sp_pos.x - fa_pos.x) * t_lerp,
                fa_pos.y + (sp_pos.y - fa_pos.y) * t_lerp,
                fa_pos.z + (sp_pos.z - fa_pos.z) * t_lerp
            };

            if (new_progress >= 1.0) {
                truck->setProperty("status", Value::string("loading"));
                truck->setProperty("route_progress", Value::number(0));
                truck->position = sp_pos;

                for (auto& [wid, wi] : wg.workflow_instances) {
                    if (wi.def_id == "haulage_flow" && wi.current_step_id == "returning"
                        && wi.status == "running") {
                        wg.advanceWorkflow(wid, "truck_returned");
                    }
                }
            }
        }
    }

    // ── 4. Factory processes ore into metal ───────────────────────────

    {
        auto* fac = wg.getEntity("factory-smelter");
        if (fac) {
            double input_buf = fac->getProperty("input_buffer").num_val;
            double output_buf = fac->getProperty("output_buffer").num_val;
            double input_rate = fac->getProperty("input_rate_tph").num_val;
            double output_rate = fac->getProperty("output_rate_tph").num_val;
            double processed = fac->getProperty("processed_total").num_val;

            double can_process = std::min(input_buf, input_rate * sim_dt / 3600.0);
            double produced = can_process * (output_rate / input_rate);

            if (can_process > 0) {
                fac->setProperty("input_buffer", Value::number(input_buf - can_process));
                fac->setProperty("output_buffer", Value::number(output_buf + produced));
                fac->setProperty("processed_total", Value::number(processed + can_process));

                // Advance processing workflow
                for (auto& [wid, wi] : wg.workflow_instances) {
                    if (wi.def_id == "processing_flow" && wi.status == "running") {
                        if (wi.current_step_id == "receiving") {
                            wg.advanceWorkflow(wid, "batch_ready");
                        } else if (wi.current_step_id == "smelting") {
                            wg.advanceWorkflow(wid, "smelt_complete");
                        }
                    }
                }
            }
        }
    }

    // ── 5. Industry consumes metal ───────────────────────────────────

    {
        auto* fac = wg.getEntity("factory-smelter");
        auto* ind = wg.getEntity("industry-steelworks");
        if (fac && ind) {
            double output_buf = fac->getProperty("output_buffer").num_val;
            double demand_rate = ind->getProperty("demand_rate_tph").num_val;
            double received = ind->getProperty("received_total").num_val;

            double consumed = std::min(output_buf, demand_rate * sim_dt / 3600.0);
            if (consumed > 0) {
                fac->setProperty("output_buffer", Value::number(output_buf - consumed));
                ind->setProperty("received_total", Value::number(received + consumed));

                for (auto& [wid, wi] : wg.workflow_instances) {
                    if (wi.def_id == "processing_flow" && wi.current_step_id == "dispatching"
                        && wi.status == "running") {
                        wg.advanceWorkflow(wid, "dispatched");
                    }
                }
            }
        }
    }

    // ── 6. Seam depletion — cancel intents ───────────────────────────

    for (auto& sid : {"seam-coal", "seam-iron"}) {
        auto* seam = wg.getEntity(sid);
        if (!seam) continue;
        double remaining = seam->getProperty("remaining_tonnes").num_val;
        if (remaining <= 0) {
            auto intents_for = wg.getIntentsForEntity(sid);
            for (auto* intent : intents_for) wg.cancelIntent(intent->id);
        }
    }

    // ── 7. WorldGraph housekeeping ───────────────────────────────────

    wg.tickAll();
}

// ── Main ────────────────────────────────────────────────────────────────────

int main() {
    WorldGraph wg;
    setupMiningScene(wg);

    std::cout << "Mining scene initialized:\n";
    std::cout << "  Entities: " << wg.entities.entities.size() << "\n";
    std::cout << "  Relations: " << wg.relations.relations.size() << "\n";
    std::cout << "  Intents: " << wg.intents.size() << "\n";
    std::cout << "  Contracts: " << wg.contracts.size() << "\n";
    std::cout << "  Workflows: " << wg.workflow_instances.size() << "\n";

    // Tick thread
    std::atomic<bool> running{true};
    std::thread ticker([&]() {
        while (running.load()) {
            simulationTick(wg, 0.5f);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    });

    // HTTP server
    crow::SimpleApp app;
    app.loglevel(crow::LogLevel::Warning);

    // Serve the GUI
    CROW_ROUTE(app, "/")
    ([&]() {
        auto page = crow::response(readFile("../client/mining.html"));
        page.set_header("Content-Type", "text/html; charset=utf-8");
        return page;
    });

    // World model state — the only API endpoint that matters
    CROW_ROUTE(app, "/state")
    ([&]() {
        std::lock_guard<std::mutex> lock(wg.mtx);
        json state = wg.toJson();
        state["tick"] = tick_count;

        // Add flow graph for the GUI
        state["flow_graph"] = extractFlowGraph(wg.relations, "feeds_into", {"capacity", "current_flow"});

        auto resp = crow::response(state.dump());
        resp.set_header("Content-Type", "application/json");
        resp.set_header("Access-Control-Allow-Origin", "*");
        return resp;
    });

    std::cout << "\nMining server running on http://localhost:9090\n";
    app.port(9090).multithreaded().run();

    running.store(false);
    ticker.join();
    return 0;
}
