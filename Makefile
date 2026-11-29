VERILATOR ?= verilator
PYTHON ?= python3
TILE_SIZE ?= 16
JOBS ?= 2

TOP := dot_accel
RTL := rtl/$(TOP).sv
BUILD := build
CONFIG := $(BUILD)/tile-$(TILE_SIZE)
OBJ_DIR := $(CONFIG)/obj_dir
SIM := $(OBJ_DIR)/V$(TOP)
REFERENCE := $(CONFIG)/dot_reference.o
SIM_SOURCE := sim/sim_main.cpp
BENCH_CSV := $(BUILD)/benchmark.csv
BENCH_SVG := $(BUILD)/benchmark.svg
TRACE := $(BUILD)/pingpong.vcd

VERILATOR_FLAGS := --top-module $(TOP) -GTILE_SIZE=$(TILE_SIZE) -Wall --assert
QUANT_DIR := $(BUILD)/quantized
QUANT_OBJ := $(QUANT_DIR)/obj_dir
QUANT_SIM := $(QUANT_OBJ)/Vquant_accel
QUANT_RTL := $(RTL) rtl/requantize.sv rtl/quant_accel.sv
QUANT_DRIVER := $(QUANT_DIR)/quant_driver.o
QUANT_FLAGS := --top-module quant_accel -Wall --assert
REQUANT_RTL ?= rtl/requantize.sv
REQUANT_OBJ := $(BUILD)/requant/obj_dir
REQUANT_SIM := $(REQUANT_OBJ)/Vrequantize
VERIFICATION_REPORT := $(BUILD)/verification.md

.DEFAULT_GOAL := test
.PHONY: lint lint-quant test test-quant benchmark benchmark-quant trace verify-experiment verify-quant
.PHONY: build-requant build-quant coverage verify-coverage

lint:
	$(VERILATOR) --lint-only $(VERILATOR_FLAGS) $(RTL)

lint-quant:
	$(VERILATOR) --lint-only $(QUANT_FLAGS) $(QUANT_RTL)

test: $(SIM)
	$(SIM) --test

test-quant: $(QUANT_SIM)
	$(QUANT_SIM)

build-quant: $(QUANT_SIM)

build-requant: $(REQUANT_SIM)

coverage:
	$(PYTHON) scripts/verify_coverage.py --build "$(abspath $(BUILD))" --jobs "$(JOBS)" \
		--verilator "$(VERILATOR)" --make "$(MAKE)"

verify-coverage: coverage
	cmp "$(VERIFICATION_REPORT)" docs/verification-results.md

benchmark-quant: $(QUANT_SIM)
	$(QUANT_SIM) --bench > $(BUILD)/quantized.csv.tmp
	mv $(BUILD)/quantized.csv.tmp $(BUILD)/quantized.csv

verify-quant: benchmark-quant
	cmp $(BUILD)/quantized.csv docs/quantized-results.csv

benchmark: $(SIM)
	$(SIM) --bench > $(BENCH_CSV).tmp
	mv $(BENCH_CSV).tmp $(BENCH_CSV)
	$(PYTHON) scripts/summarize_benchmark.py $(BENCH_CSV) $(BENCH_SVG)

verify-experiment: benchmark
	cmp $(BENCH_CSV) docs/results.csv
	cmp $(BENCH_SVG) docs/benchmark.svg

trace: $(SIM)
	$(SIM) --trace $(TRACE)

$(SIM): $(RTL) $(SIM_SOURCE) sim/dot_reference.h $(REFERENCE) Makefile
	# Verilator links the C object, but its generated Makefile omits it as a prerequisite.
	$(RM) $@
	$(VERILATOR) --cc --exe --build -j $(JOBS) --trace $(VERILATOR_FLAGS) \
		--Mdir $(OBJ_DIR) -CFLAGS "-std=c++17 -DDOT_TILE_SIZE=$(TILE_SIZE)" $(RTL) \
		"$(abspath $(SIM_SOURCE))" "$(abspath $(REFERENCE))"

$(REFERENCE): sim/dot_reference.c sim/dot_reference.h Makefile
	mkdir -p $(CONFIG)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -c $< -o $@

$(QUANT_DRIVER): sw/quant_driver.c sw/quant_driver.h Makefile
	mkdir -p $(QUANT_DIR)
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror -c $< -o $@

$(QUANT_SIM): $(QUANT_RTL) sim/quant_sim.cpp sim/requant_reference.h $(QUANT_DRIVER) $(REFERENCE) Makefile
	$(RM) $@
	$(VERILATOR) --cc --exe --build -j $(JOBS) $(QUANT_FLAGS) \
		--Mdir $(QUANT_OBJ) -CFLAGS "-std=c++17 -I$(abspath sw)" $(QUANT_RTL) \
		"$(abspath sim/quant_sim.cpp)" "$(abspath $(QUANT_DRIVER))" "$(abspath $(REFERENCE))"

$(REQUANT_SIM): $(REQUANT_RTL) sim/requant_verify.cpp sim/requant_reference.h Makefile
	mkdir -p $(REQUANT_OBJ)
	$(RM) $@
	$(VERILATOR) --cc --exe --build -j $(JOBS) --top-module requantize -Wall \
		--Mdir $(REQUANT_OBJ) -CFLAGS "-std=c++17" "$(REQUANT_RTL)" "$(abspath sim/requant_verify.cpp)"
