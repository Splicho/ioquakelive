CXX ?= c++
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Wall -Wextra -Wpedantic -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections
.PHONY: all clean test
all: ioql-native-host
ioql-native-host: src/main.cpp src/peer_result.hpp src/build_profiles.hpp src/compat_elf.hpp src/account.hpp src/proxy.hpp src/file.hpp src/sha256.hpp src/integrity.hpp src/proc_maps.hpp src/inventory.hpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $@ $< -ldl -pthread
test: tests/peer_test.cpp src/peer_result.hpp
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o peer-test tests/peer_test.cpp -pthread
	./peer-test
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -DIOQL_TEST_NO_PIDFD -o peer-test-no-pidfd tests/peer_test.cpp -pthread
	./peer-test-no-pidfd
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o helpers-test tests/helpers_test.cpp
	./helpers-test
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o integrity-test tests/integrity_test.cpp -ldl
	./integrity-test
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o memory-test tests/memory_test.cpp
	./memory-test
clean:
	rm -f ioql-native-host peer-test peer-test-no-pidfd helpers-test integrity-test memory-test
