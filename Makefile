CXX ?= c++
CXXFLAGS ?= -O2 -g
# Optimization flags for the shipped static binary. -O3 + LTO measurably speeds
# up startup (schedule YAML loading) and hot paths; -DNDEBUG is passed on the
# command line next to these flags.
OPT_FLAGS ?= -O3 -flto
THREAD_FLAGS ?= -pthread
BUILD_DIR ?= build

CPP_HEADERS := $(wildcard src/*.hpp)
NATIVE_SOURCES := $(wildcard src/*.cpp)

NATIVE_SCHEDULER := $(BUILD_DIR)/m2energetic-scheduler-native
NATIVE_BIN_DIR ?= ../M2Energetic/bin
NATIVE_BIN_NAME ?= m2energetic-scheduler-native-linux-amd64
NATIVE_BIN_NAME_ARM64 ?= m2energetic-scheduler-native-linux-arm64

STATIC_DEPS_ROOT ?= $(CURDIR)/.cache/static-deps
STATIC_TARGET ?= x86_64-linux-musl
STATIC_TARGET_ARM64 ?= aarch64-linux-musl
STATIC_DEPS_PREFIX := $(STATIC_DEPS_ROOT)/$(STATIC_TARGET)/prefix
STATIC_DEPS_PREFIX_ARM64 := $(STATIC_DEPS_ROOT)/$(STATIC_TARGET_ARM64)/prefix
STATIC_SCHEDULER := $(BUILD_DIR)/m2energetic-scheduler-native-static
STATIC_SCHEDULER_ARM64 := $(BUILD_DIR)/m2energetic-scheduler-native-static-arm64
STATIC_DEPS_STAMP := $(STATIC_DEPS_PREFIX)/lib/libz.a
STATIC_DEPS_STAMP_ARM64 := $(STATIC_DEPS_PREFIX_ARM64)/lib/libz.a

# The static build is self-contained and stripped while linking (-s); the host
# strip tool cannot handle foreign architectures, so no separate strip step.
STATIC_LINK_FLAGS := $(OPT_FLAGS) -DNDEBUG -pthread -std=c++17 -static -s -DM2ENERGETIC_MYSQL

MYSQL_CFLAGS ?= $(shell mysql_config --cflags 2>/dev/null || pkg-config --cflags mysqlclient 2>/dev/null)
MYSQL_LIBS ?= $(shell mysql_config --libs 2>/dev/null || pkg-config --libs mysqlclient 2>/dev/null)
ZLIB_LIBS ?= -lz

MYSQL_CONNECTION_TEST := $(BUILD_DIR)/mysql_connection_string_test
SCHEDULE_SELECTION_TEST := $(BUILD_DIR)/schedule_selection_test
CONCEPT_MATERIALIZATION_TEST := $(BUILD_DIR)/concept_materialization_test
MYSQL_INTEGRATION_TEST := $(BUILD_DIR)/mysql_executor_integration_test
TRIGGER_CONTEXT_TEST := $(BUILD_DIR)/trigger_context_test
PHP_SESSION_DATA_TEST := $(BUILD_DIR)/php_session_data_test
PRODUCT_CONTEXT_TEST := $(BUILD_DIR)/product_context_test
QUERY_GRAPH_TEST := $(BUILD_DIR)/query_graph_test
PRE_PIPELINE_TEST := $(BUILD_DIR)/pre_pipeline_test
NATIVE_TEST_BINS := $(BUILD_DIR)/hash_test $(BUILD_DIR)/crypto_test $(BUILD_DIR)/json_test $(BUILD_DIR)/yaml_test $(BUILD_DIR)/config_test $(BUILD_DIR)/php_serialize_test $(BUILD_DIR)/cache_test $(BUILD_DIR)/auto_products_test $(BUILD_DIR)/mysql_executor_pool_test $(BUILD_DIR)/trigger_payload_test

.PHONY: all native native-binary native-smoke native-static native-static-arm64 native-binary-arm64 static-deps static-deps-arm64 test mysql-integration-test clean

all: native

static-deps:
	@M2ENERGETIC_STATIC_DEPS_DIR=$(CURDIR)/.cache/static-deps/$(STATIC_TARGET) M2ENERGETIC_STATIC_TARGET=$(STATIC_TARGET) \
		./scripts/build_static_deps.sh

static-deps-arm64:
	@M2ENERGETIC_STATIC_DEPS_DIR=$(CURDIR)/.cache/static-deps/$(STATIC_TARGET_ARM64) M2ENERGETIC_STATIC_TARGET=$(STATIC_TARGET_ARM64) \
		./scripts/build_static_deps.sh

$(STATIC_DEPS_STAMP):
	@M2ENERGETIC_STATIC_DEPS_DIR=$(CURDIR)/.cache/static-deps/$(STATIC_TARGET) M2ENERGETIC_STATIC_TARGET=$(STATIC_TARGET) \
		./scripts/build_static_deps.sh

$(STATIC_DEPS_STAMP_ARM64):
	@M2ENERGETIC_STATIC_DEPS_DIR=$(CURDIR)/.cache/static-deps/$(STATIC_TARGET_ARM64) M2ENERGETIC_STATIC_TARGET=$(STATIC_TARGET_ARM64) \
		./scripts/build_static_deps.sh

native: $(NATIVE_SCHEDULER)

# Development build against the distribution libraries of the build container.
$(NATIVE_SCHEDULER): $(NATIVE_SOURCES) $(CPP_HEADERS)
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc $(NATIVE_SOURCES) $(MYSQL_LIBS) $(ZLIB_LIBS) -o $@

# Produces a self-contained executable (musl libc, libstdc++, OpenSSL, MySQL
# client and zlib linked in) so end users need no runtime libraries at all.
native-static: $(STATIC_SCHEDULER)

$(STATIC_SCHEDULER): $(NATIVE_SOURCES) $(CPP_HEADERS) $(STATIC_DEPS_STAMP)
	@mkdir -p $(BUILD_DIR)
	zig c++ $(STATIC_LINK_FLAGS) -target $(STATIC_TARGET) \
		-I$(STATIC_DEPS_PREFIX)/include -I$(STATIC_DEPS_PREFIX)/include/mariadb -Isrc \
		$(NATIVE_SOURCES) \
		$(STATIC_DEPS_PREFIX)/lib/libmariadb.a \
		$(STATIC_DEPS_PREFIX)/lib/libssl.a \
		$(STATIC_DEPS_PREFIX)/lib/libcrypto.a \
		$(STATIC_DEPS_PREFIX)/lib/libz.a \
		-o $@

native-static-arm64: $(STATIC_SCHEDULER_ARM64)

$(STATIC_SCHEDULER_ARM64): $(NATIVE_SOURCES) $(CPP_HEADERS) $(STATIC_DEPS_STAMP_ARM64)
	@mkdir -p $(BUILD_DIR)
	zig c++ $(STATIC_LINK_FLAGS) -target $(STATIC_TARGET_ARM64) \
		-I$(STATIC_DEPS_PREFIX_ARM64)/include -I$(STATIC_DEPS_PREFIX_ARM64)/include/mariadb -Isrc \
		$(NATIVE_SOURCES) \
		$(STATIC_DEPS_PREFIX_ARM64)/lib/libmariadb.a \
		$(STATIC_DEPS_PREFIX_ARM64)/lib/libssl.a \
		$(STATIC_DEPS_PREFIX_ARM64)/lib/libcrypto.a \
		$(STATIC_DEPS_PREFIX_ARM64)/lib/libz.a \
		-o $@

# Publishes the static binary next to the Go scheduler binaries.
native-binary: $(STATIC_SCHEDULER)
	@mkdir -p $(NATIVE_BIN_DIR)
	cp $(STATIC_SCHEDULER) $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME).tmp
	chmod 755 $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME).tmp
	mv -f $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME).tmp $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME)

native-binary-arm64: $(STATIC_SCHEDULER_ARM64)
	@mkdir -p $(NATIVE_BIN_DIR)
	cp $(STATIC_SCHEDULER_ARM64) $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME_ARM64).tmp
	chmod 755 $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME_ARM64).tmp
	mv -f $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME_ARM64).tmp $(NATIVE_BIN_DIR)/$(NATIVE_BIN_NAME_ARM64)

native-smoke: $(NATIVE_SCHEDULER)
	bash tests/native_scheduler_smoke.sh $(abspath $(NATIVE_SCHEDULER))

$(MYSQL_CONNECTION_TEST): tests/mysql_connection_string.cpp src/mysql_executor.cpp src/mysql_executor.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/mysql_connection_string.cpp src/mysql_executor.cpp -o $@

$(SCHEDULE_SELECTION_TEST): tests/schedule_selection.cpp src/schedule_selector.cpp src/schedule_selector.hpp src/snapshot.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/schedule_selection.cpp src/schedule_selector.cpp -o $@

$(CONCEPT_MATERIALIZATION_TEST): tests/concept_materialization.cpp src/concept_materializer.cpp src/concept_materializer.hpp src/mysql_executor.cpp src/mysql_executor.hpp src/mysql_executor_pool.cpp src/mysql_executor_pool.hpp src/snapshot.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/concept_materialization.cpp src/concept_materializer.cpp src/mysql_executor.cpp src/mysql_executor_pool.cpp -o $@

$(TRIGGER_CONTEXT_TEST): tests/trigger_context.cpp src/trigger_context.cpp src/trigger_context.hpp src/trigger_payload.hpp src/concept_materializer.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/trigger_context.cpp src/trigger_context.cpp -o $@

$(PHP_SESSION_DATA_TEST): tests/php_session_data.cpp src/php_session_data.cpp src/php_session_data.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/php_session_data.cpp src/php_session_data.cpp $(ZLIB_LIBS) -o $@

$(PRODUCT_CONTEXT_TEST): tests/product_context.cpp src/product_context.cpp src/product_context.hpp src/mysql_executor.cpp src/mysql_executor.hpp
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc tests/product_context.cpp src/product_context.cpp src/mysql_executor.cpp $(MYSQL_LIBS) -o $@

$(QUERY_GRAPH_TEST): tests/query_graph.cpp src/query_graph.cpp src/query_graph.hpp src/cache.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp src/log.hpp src/snapshot.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/query_graph.cpp src/query_graph.cpp src/cache.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp -o $@

$(PRE_PIPELINE_TEST): tests/pre_pipeline.cpp src/pre_pipeline.cpp src/pre_pipeline.hpp src/query_graph.cpp src/query_graph.hpp src/cache.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp src/log.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/pre_pipeline.cpp src/pre_pipeline.cpp src/query_graph.cpp src/cache.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp -o $@

$(BUILD_DIR)/hash_test: tests/hash.cpp src/hash.cpp src/hash.hpp src/text.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/hash.cpp src/hash.cpp src/text.cpp -o $@

$(BUILD_DIR)/crypto_test: tests/crypto.cpp src/crypto.cpp src/crypto.hpp src/chacha20_poly1305.cpp src/chacha20_poly1305.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/crypto.cpp src/crypto.cpp src/chacha20_poly1305.cpp -o $@

$(BUILD_DIR)/json_test: tests/json.cpp src/json.cpp src/json.hpp src/yaml.cpp src/text.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/json.cpp src/json.cpp src/yaml.cpp src/text.cpp -o $@

$(BUILD_DIR)/yaml_test: tests/yaml.cpp src/yaml.cpp src/yaml.hpp src/text.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/yaml.cpp src/yaml.cpp src/text.cpp -o $@

$(BUILD_DIR)/config_test: tests/config.cpp src/config.cpp src/config.hpp src/text.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/config.cpp src/config.cpp src/text.cpp -o $@

$(BUILD_DIR)/php_serialize_test: tests/php_serialize.cpp src/php_serialize.cpp src/php_serialize.hpp src/yaml.cpp src/text.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/php_serialize.cpp src/php_serialize.cpp src/yaml.cpp src/text.cpp -o $@

$(BUILD_DIR)/cache_test: tests/cache.cpp src/cache.cpp src/cache.hpp src/query_graph.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp src/log.hpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -Isrc tests/cache.cpp src/cache.cpp src/query_graph.cpp src/hash.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp -o $@

$(BUILD_DIR)/auto_products_test: tests/auto_products.cpp src/auto_products.cpp src/auto_products.hpp src/schema_type.cpp src/schema_type.hpp src/mysql_executor.cpp src/hash.cpp src/json.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp src/log.hpp
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc tests/auto_products.cpp src/auto_products.cpp src/schema_type.cpp src/mysql_executor.cpp src/hash.cpp src/json.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/log.cpp $(MYSQL_LIBS) -o $@

$(BUILD_DIR)/trigger_payload_test: tests/trigger_payload.cpp src/trigger_payload.cpp src/trigger_payload.hpp src/json.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/mysql_executor.cpp src/trigger_context.cpp src/log.cpp src/log.hpp
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc tests/trigger_payload.cpp src/trigger_payload.cpp src/json.cpp src/yaml.cpp src/text.cpp src/value.cpp src/value_access.cpp src/mysql_executor.cpp src/trigger_context.cpp src/log.cpp $(MYSQL_LIBS) -o $@

$(BUILD_DIR)/mysql_executor_pool_test: tests/mysql_executor_pool.cpp src/mysql_executor_pool.cpp src/mysql_executor_pool.hpp src/mysql_executor.cpp src/mysql_executor.hpp
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc tests/mysql_executor_pool.cpp src/mysql_executor_pool.cpp src/mysql_executor.cpp $(MYSQL_LIBS) -o $@

$(MYSQL_INTEGRATION_TEST): tests/mysql_executor_integration.cpp src/concept_materializer.cpp src/concept_materializer.hpp src/mysql_executor.cpp src/mysql_executor.hpp src/snapshot.hpp
	@test -n "$(strip $(MYSQL_CFLAGS))" || { echo "MySQL client development headers are required" >&2; exit 1; }
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(THREAD_FLAGS) -std=c++17 -DM2ENERGETIC_MYSQL $(MYSQL_CFLAGS) -Isrc tests/mysql_executor_integration.cpp src/concept_materializer.cpp src/mysql_executor.cpp $(MYSQL_LIBS) -o $@

test: $(NATIVE_TEST_BINS) $(MYSQL_CONNECTION_TEST) $(SCHEDULE_SELECTION_TEST) $(CONCEPT_MATERIALIZATION_TEST) $(TRIGGER_CONTEXT_TEST) $(PHP_SESSION_DATA_TEST) $(PRODUCT_CONTEXT_TEST) $(QUERY_GRAPH_TEST) $(PRE_PIPELINE_TEST)
	$(MYSQL_CONNECTION_TEST)
	$(SCHEDULE_SELECTION_TEST)
	$(CONCEPT_MATERIALIZATION_TEST)
	$(TRIGGER_CONTEXT_TEST)
	$(PHP_SESSION_DATA_TEST)
	$(PRODUCT_CONTEXT_TEST)
	$(QUERY_GRAPH_TEST)
	$(PRE_PIPELINE_TEST)
	$(BUILD_DIR)/hash_test
	$(BUILD_DIR)/crypto_test
	$(BUILD_DIR)/json_test
	$(BUILD_DIR)/yaml_test
	$(BUILD_DIR)/config_test
	$(BUILD_DIR)/php_serialize_test
	$(BUILD_DIR)/cache_test
	$(BUILD_DIR)/auto_products_test
	$(BUILD_DIR)/mysql_executor_pool_test
	$(BUILD_DIR)/trigger_payload_test

mysql-integration-test: $(MYSQL_INTEGRATION_TEST)
	@test -n "$$M2ENERGETIC_TEST_MYSQL_CONNECTION" || { echo "Set M2ENERGETIC_TEST_MYSQL_CONNECTION without printing its value" >&2; exit 1; }
	$(MYSQL_INTEGRATION_TEST)

clean:
	rm -rf $(BUILD_DIR)
