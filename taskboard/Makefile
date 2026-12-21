# The task log core as a library, and its generic host. Needs a C11 compiler and the vendored SQLite.
#   make            builds build/libtaskboard.a and build/lb
#   make check      runs the core's unit tests and the smoke test against the built lb
CC ?= cc
CFLAGS ?= -O2
CORE = ../src/lb.c ../src/lb_live.c ../src/agents.c ../src/importer.c ../src/board.c
BUILD = build
STD = -std=c11 -D_POSIX_C_SOURCE=200809L -Wall

all: $(BUILD)/libtaskboard.a $(BUILD)/lb

$(BUILD)/sqlite3.o: ../vendor/sqlite/sqlite3.c
	@mkdir -p $(BUILD)
	$(CC) -O1 -w -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -c $< -o $@

$(BUILD)/core-%.o: ../src/%.c $(wildcard ../src/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(STD) $(CFLAGS) -c $< -o $@

$(BUILD)/libtaskboard.a: $(patsubst ../src/%.c,$(BUILD)/core-%.o,$(CORE))
	$(AR) rcs $@ $^

$(BUILD)/lb: host_posix.c $(BUILD)/libtaskboard.a $(BUILD)/sqlite3.o
	$(CC) $(STD) $(CFLAGS) $< $(BUILD)/libtaskboard.a $(BUILD)/sqlite3.o -lm -ldl -o $@

check: all
	$(CC) $(STD) $(CFLAGS) -w ../tests/test_lb.c $(BUILD)/libtaskboard.a $(BUILD)/sqlite3.o -lm -ldl -o $(BUILD)/test_lb
	cd $(BUILD) && ./test_lb
	sh smoke.sh $(BUILD)/lb

clean:
	rm -rf $(BUILD)

.PHONY: all check clean
