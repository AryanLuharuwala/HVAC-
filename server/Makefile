# ════════════════════════════════════════════════════════════════════════════════
# Surds Digital Twin Server — Modular Build
# ════════════════════════════════════════════════════════════════════════════════

CXX      ?= g++
CXXFLAGS  = -std=c++17 -O2 -Wall
INCLUDES  = -I../deps/crow/include -I../deps/asio/include
DEFINES   = -DASIO_STANDALONE -DCROW_USE_BOOST=0
LDFLAGS   = -lpthread -lhiredis

# Lua (needed for MODULE_AUTOMATION and MODULE_ANALYTICS with Lua scripts)
LUA_FLAGS = $(shell pkg-config --cflags --libs lua 2>/dev/null || echo "-llua -lm -ldl")

SRC       = surds_server.cpp
OUT       = surds_server

# ── Module flags ──
# Each -DMODULE_X includes that module at compile time
MODULE_HVAC         = -DMODULE_HVAC
MODULE_DATACENTER   = -DMODULE_DATACENTER
MODULE_BMS_INGRESS  = -DMODULE_BMS_INGRESS
MODULE_AUTOMATION   = -DMODULE_AUTOMATION
MODULE_ANALYTICS    = -DMODULE_ANALYTICS
MODULE_ML           = -DMODULE_ML
MODULE_WORKFLOWS    = -DMODULE_WORKFLOWS

ALL_MODULES = $(MODULE_HVAC) $(MODULE_DATACENTER) $(MODULE_BMS_INGRESS) \
              $(MODULE_AUTOMATION) $(MODULE_ANALYTICS) $(MODULE_ML) $(MODULE_WORKFLOWS)

# ════════════════════════════════════════════════════════════════════════════════
# Build targets
# ════════════════════════════════════════════════════════════════════════════════

# Default: build with all modules
.PHONY: all
all: all-modules

# All modules enabled
.PHONY: all-modules
all-modules:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(ALL_MODULES) $(SRC) -o $(OUT) $(LDFLAGS) $(LUA_FLAGS)
	@echo "Built: $(OUT) (all modules)"

# HVAC only (no automation/Lua needed)
.PHONY: hvac-only
hvac-only:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(MODULE_HVAC) $(SRC) -o $(OUT) $(LDFLAGS)
	@echo "Built: $(OUT) (HVAC only, no Lua)"

# HVAC + Automation (with Lua)
.PHONY: hvac-auto
hvac-auto:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(MODULE_HVAC) $(MODULE_AUTOMATION) $(SRC) -o $(OUT) $(LDFLAGS) $(LUA_FLAGS)
	@echo "Built: $(OUT) (HVAC + Automation)"

# HVAC + Datacenter + Automation
.PHONY: hvac-dc
hvac-dc:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(MODULE_HVAC) $(MODULE_DATACENTER) $(MODULE_AUTOMATION) $(SRC) -o $(OUT) $(LDFLAGS) $(LUA_FLAGS)
	@echo "Built: $(OUT) (HVAC + Datacenter + Automation)"

# BMS Ingress only (lightweight, no Lua)
.PHONY: bms-only
bms-only:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(MODULE_BMS_INGRESS) $(SRC) -o $(OUT) $(LDFLAGS)
	@echo "Built: $(OUT) (BMS Ingress only)"

# Full building management: HVAC + Datacenter + BMS + Automation
.PHONY: building
building:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) \
		$(MODULE_HVAC) $(MODULE_DATACENTER) $(MODULE_BMS_INGRESS) $(MODULE_AUTOMATION) \
		$(SRC) -o $(OUT) $(LDFLAGS) $(LUA_FLAGS)
	@echo "Built: $(OUT) (Full building management)"

# Analytics & ML stack (needs Lua for analytics scripts)
.PHONY: analytics
analytics:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) \
		$(MODULE_HVAC) $(MODULE_AUTOMATION) $(MODULE_ANALYTICS) $(MODULE_ML) $(MODULE_WORKFLOWS) \
		$(SRC) -o $(OUT) $(LDFLAGS) $(LUA_FLAGS)
	@echo "Built: $(OUT) (HVAC + Analytics + ML + Workflows)"

# Minimal core (no modules — just entity/schema/relation API)
.PHONY: core-only
core-only:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) $(SRC) -o $(OUT) $(LDFLAGS)
	@echo "Built: $(OUT) (core only, no modules)"

# Custom build: pass MODULES="HVAC AUTOMATION ML" on command line
.PHONY: custom
custom:
	$(CXX) $(CXXFLAGS) $(INCLUDES) $(DEFINES) \
		$(foreach m,$(MODULES),-DMODULE_$(m)) \
		$(SRC) -o $(OUT) $(LDFLAGS) \
		$(if $(filter AUTOMATION,$(MODULES)),$(LUA_FLAGS),) \
		$(if $(filter ANALYTICS,$(MODULES)),$(LUA_FLAGS),)
	@echo "Built: $(OUT) (modules: $(MODULES))"

.PHONY: clean
clean:
	rm -f $(OUT)

.PHONY: help
help:
	@echo "Surds Server Build Targets:"
	@echo "  make all-modules   — All modules (default)"
	@echo "  make hvac-only     — HVAC only, no Lua dependency"
	@echo "  make hvac-auto     — HVAC + Automation (Lua rules)"
	@echo "  make hvac-dc       — HVAC + Datacenter + Automation"
	@echo "  make bms-only      — BMS Ingress only (lightweight)"
	@echo "  make building      — Full building: HVAC + DC + BMS + Automation"
	@echo "  make analytics     — HVAC + Automation + Analytics + ML + Workflows"
	@echo "  make core-only     — Bare core (entity/schema API only)"
	@echo "  make custom MODULES='HVAC AUTOMATION ML' — Pick your own"
	@echo "  make clean         — Remove binary"
