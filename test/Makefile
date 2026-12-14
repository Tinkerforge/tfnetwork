# Builds all tests by default, or a single test with "make <test>", for example
# "make test_server_protocol". Set SANITIZE=1 to build with AddressSanitizer and
# UndefinedBehaviorSanitizer, for example "make SANITIZE=1".

TFTOOLS ?= ../../tftools/src

CXXFLAGS ?= -O2 -ggdb -Wall -Wextra
CPPFLAGS += -I . -I $(TFTOOLS) -DTF_NETWORK_DEBUG_LOG=1

ifeq ($(SANITIZE),1)
SANITIZE_FLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer
endif

COMMON_SOURCES := $(TFTOOLS)/TFTools/Micros.cpp ../src/TFNetwork.cpp test_common.cpp
CLIENT_SOURCES := ../src/TFGenericTCPClient.cpp ../src/TFModbusTCPClient.cpp ../src/TFModbusTCPCommon.cpp
POOL_SOURCES   := $(CLIENT_SOURCES) ../src/TFGenericTCPClientPool.cpp ../src/TFModbusTCPClientPool.cpp
SERVER_SOURCES := ../src/TFModbusTCPCommon.cpp ../src/TFModbusTCPServer.cpp

CLIENT_TESTS := test_client test_client_simple test_client_protocol
POOL_TESTS   := test_pool test_pool_simple test_pool_abort
SERVER_TESTS := test_server test_server_protocol test_sun_spec
TESTS        := $(CLIENT_TESTS) $(POOL_TESTS) $(SERVER_TESTS)

HEADERS := $(wildcard ../src/*.h lwip/*.h Arduino.h $(TFTOOLS)/*.h $(TFTOOLS)/TFTools/*.h)

# Changes to the build flags (e.g. toggling SANITIZE) have to trigger a rebuild
BUILD_FLAGS := $(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SANITIZE_FLAGS) $(LDFLAGS)
$(shell echo '$(BUILD_FLAGS)' | cmp -s - .build_flags || echo '$(BUILD_FLAGS)' > .build_flags)

.PHONY: all clean

all: $(TESTS)

$(CLIENT_TESTS): %: %.cpp $(COMMON_SOURCES) $(CLIENT_SOURCES)
$(POOL_TESTS): %: %.cpp $(COMMON_SOURCES) $(POOL_SOURCES)
$(SERVER_TESTS): %: %.cpp $(COMMON_SOURCES) $(SERVER_SOURCES)

$(TESTS): $(HEADERS) .build_flags
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SANITIZE_FLAGS) $(filter %.cpp,$^) $(LDFLAGS) -o $@

clean:
	rm -f $(TESTS) .build_flags
