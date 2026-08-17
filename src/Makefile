# 本机(x86)验证用 Makefile: 编译重建源码并跑回归测试
# 交叉编译: make CXX=mips-linux-gnu-g++

CXX     ?= g++
CXXFLAGS += -Wall -g -O2 -I. -I../inc

TESTS = test_mp4 test_codecs test_edges test_interfaces

all: libmp4_reimpl.a $(TESTS)

test_file: test_file.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ test_file.o -L. -lmp4_reimpl -lpthread

repack_h264: repack_h264.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ repack_h264.o -L. -lmp4_reimpl -lpthread

libmp4_reimpl.a: libmp4.o
	$(AR) -cr $@ $^

test_mp4: test_mp4.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ test_mp4.o -L. -lmp4_reimpl -lpthread

test_codecs: test_codecs.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ test_codecs.o -L. -lmp4_reimpl -lpthread

test_edges: test_edges.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ test_edges.o -L. -lmp4_reimpl -lpthread

test_interfaces: test_interfaces.o libmp4_reimpl.a
	$(CXX) $(CXXFLAGS) -o $@ test_interfaces.o -L. -lmp4_reimpl -lpthread

check: all
	@set -e; for test in $(TESTS); do ./$$test; done

sanitize:
	@set -e; for source in test_mp4.cpp test_codecs.cpp test_edges.cpp test_interfaces.cpp; do \
		binary=/tmp/$${source%.cpp}_asan; \
		$(CXX) -std=c++11 -g -O1 -fsanitize=address,undefined \
			-fno-omit-frame-pointer -I../inc libmp4.cpp $$source -o $$binary -lpthread; \
		ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 $$binary; \
	done

clean:
	rm -f *.o *.a $(TESTS) test_file repack_h264

.PHONY: all check sanitize clean
