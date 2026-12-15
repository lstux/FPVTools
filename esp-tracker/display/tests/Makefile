# Host-side tests of the T-HMI display firmware. Needs only g++ (and Python + Pillow for `make shots`).
#   make test     unit tests of lib/display_core (+ the tracker's CRSF/MSP/geo code it reuses)
#   make shots    render every page with simulated telemetry to build/png/*.png
#   make syntax   compile-check src/*.cpp against stub Arduino headers (not a real PlatformIO build)
CORE    := ../lib/display_core
TRK     := ../../firmware/lib/tracker_core
SRCS    := $(filter-out $(CORE)/tilepng.cpp,$(wildcard $(CORE)/*.cpp)) $(TRK)/crc8.cpp $(TRK)/crsf.cpp $(TRK)/geo.cpp $(TRK)/md5.cpp $(TRK)/msp.cpp
HDRS    := $(wildcard $(CORE)/*.h) $(wildcard $(TRK)/*.h)
CXX     ?= g++
CXXFLAGS := -std=gnu++11 -O1 -g -Wall -Wextra -Werror -I$(CORE) -I$(TRK)

.PHONY: test test-png shots syntax clean

# PNG -> tile conversion with the real decoder: needs a checkout of PNGdec (github.com/bitbank2/PNGdec, tag 1.1.7)
#   make test-png PNGDEC=/path/to/PNGdec      (CI clones it; the firmware gets it from the PlatformIO registry)
PNGDEC ?=
PNGSRC = $(PNGDEC)/src/PNGdec.cpp $(PNGDEC)/src/adler32.c $(PNGDEC)/src/crc32.c $(PNGDEC)/src/infback.c \
         $(PNGDEC)/src/inffast.c $(PNGDEC)/src/inflate.c $(PNGDEC)/src/inftrees.c $(PNGDEC)/src/zutil.c
test-png:
	@test -n "$(PNGDEC)" || { echo "PNGDEC=<PNGdec checkout> needed"; exit 2; }
	@mkdir -p build
	python3 make_png_tile.py build/tile.png build/tile_expected.raw
	$(CC) -D__LINUX__ -O1 -w -c $(filter %.c,$(PNGSRC)) -I$(PNGDEC)/src && mv *.o build/
	$(CXX) -std=gnu++11 -D__LINUX__ -O1 -Wall -Wextra -I$(CORE) -I$(TRK) -I$(PNGDEC)/src -o build/test_png test_png.cpp \
	    $(CORE)/tilepng.cpp $(PNGDEC)/src/PNGdec.cpp build/*.o -w
	./build/test_png build/tile.png build/tile_expected.raw

test: build/test_display
	./build/test_display

build/test_display: test_display.cpp frames.h $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -fsanitize=address,undefined -o $@ test_display.cpp $(SRCS)

build/shots: shots.cpp frames.h $(SRCS) $(HDRS)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -O2 -o $@ shots.cpp $(SRCS)

shots: build/shots
	python3 fake_tiles.py build/sd
	./build/shots build/sd build/png
	python3 to_png.py build/png

SYN := $(CXX) -std=gnu++11 -fsyntax-only -Wall -Wextra -Werror -Istubs -I../../firmware/tests/stubs -I$(CORE) -I$(TRK) -I../../firmware/lib/tracker_hw -I../include
syntax:
	for f in ../src/*.cpp; do $(SYN) $$f || exit 1; done

clean:
	rm -rf build
