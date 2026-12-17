# Builds all tests by default, or a single test with "make <test>", for example
# "make test_server_protocol". Set SANITIZE=1 to build with AddressSanitizer and
# UndefinedBehaviorSanitizer, for example "make SANITIZE=1". Run "make check" to
# build and run the self-checking tests, each limited to CHECK_TIMEOUT seconds.
# The other tests are manual tests that need a server or client on port 502.

TFTOOLS ?= ../../tftools/src
CHECK_TIMEOUT ?= 60

CXXFLAGS ?= -O2 -ggdb -Wall -Wextra
# A short bootloader quiet duration keeps the RCT Power tests short
CPPFLAGS += -I . -I $(TFTOOLS) -DTF_NETWORK_DEBUG_LOG=1 -DTF_RCT_POWER_CLIENT_BOOTLOADER_QUIET_DURATION=200_ms

ifeq ($(SANITIZE),1)
SANITIZE_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
endif

COMMON_SOURCES := $(TFTOOLS)/TFTools/Micros.cpp ../src/TFNetwork.cpp test_common.cpp
CLIENT_SOURCES := ../src/TFGenericTCPClient.cpp ../src/TFModbusTCPClient.cpp ../src/TFModbusTCPCommon.cpp
POOL_SOURCES   := $(CLIENT_SOURCES) ../src/TFGenericTCPClientPool.cpp ../src/TFModbusTCPClientPool.cpp
RCT_SOURCES    := ../src/TFGenericTCPClient.cpp ../src/TFGenericTCPClientPool.cpp ../src/TFRCTPowerClient.cpp ../src/TFRCTPowerClientPool.cpp
SERVER_SOURCES := ../src/TFModbusTCPCommon.cpp ../src/TFModbusTCPServer.cpp

CLIENT_TESTS := test_client test_client_simple test_client_protocol
POOL_TESTS   := test_pool test_pool_simple test_pool_abort test_pool_protocol
RCT_TESTS    := test_rct_power_protocol
SERVER_TESTS := test_server test_server_protocol test_sun_spec
TESTS        := $(CLIENT_TESTS) $(POOL_TESTS) $(RCT_TESTS) $(SERVER_TESTS)
CHECK_TESTS  := test_client_protocol test_pool_abort test_pool_protocol test_rct_power_protocol test_server_protocol

HEADERS := $(wildcard ../src/*.h lwip/*.h Arduino.h $(TFTOOLS)/*.h $(TFTOOLS)/TFTools/*.h)

BUILD_FLAGS := $(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SANITIZE_FLAGS) $(LDFLAGS)

.PHONY: all check clean FORCE

all: $(TESTS)

# Runs all self-checking tests, even if one fails or times out, and fails if any failed
check: $(CHECK_TESTS)
	@failed=""; \
	for test in $(CHECK_TESTS); do \
		timeout $(CHECK_TIMEOUT) ./$$test; \
		result=$$?; \
		if [ $$result -eq 124 ]; then printf '\nTIMEOUT %s after %ss\n' $$test $(CHECK_TIMEOUT); fi; \
		if [ $$result -ne 0 ]; then failed="$$failed $$test"; fi; \
	done; \
	if [ -n "$$failed" ]; then echo "FAILED:$$failed"; exit 1; fi; \
	echo "ALL PASSED"

# Changes to the build flags (e.g. toggling SANITIZE) have to trigger a rebuild.
# The file is only rewritten if the flags changed, so that its timestamp tracks them
.build_flags: FORCE
	@echo '$(BUILD_FLAGS)' | cmp -s - $@ || echo '$(BUILD_FLAGS)' > $@

$(CLIENT_TESTS): %: %.cpp $(COMMON_SOURCES) $(CLIENT_SOURCES)
$(POOL_TESTS): %: %.cpp $(COMMON_SOURCES) $(POOL_SOURCES)
$(RCT_TESTS): %: %.cpp $(COMMON_SOURCES) $(RCT_SOURCES)
$(SERVER_TESTS): %: %.cpp $(COMMON_SOURCES) $(SERVER_SOURCES)

$(TESTS): $(HEADERS) .build_flags
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SANITIZE_FLAGS) $(filter %.cpp,$^) $(LDFLAGS) -o $@

clean:
	rm -f $(TESTS) .build_flags
