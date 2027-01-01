CXX ?= g++
CXXFLAGS := -std=c++23 -O2 -Wall -Wextra -Wno-unused-parameter -fPIC -shared -fno-gnu-unique
PKG_CFLAGS := $(shell pkg-config --cflags hyprland pangocairo glesv2 egl)
PKG_LIBS := $(shell pkg-config --libs pangocairo glesv2 egl)

SRCS := src/main.cpp src/UniversalOSGrip.cpp src/StratumRenderer.cpp src/SurfaceProber.cpp src/LiquidGlassRenderer.cpp
TARGET := universalos-frame.so

all: $(TARGET)

$(TARGET): $(SRCS)
	$(CXX) $(CXXFLAGS) $(PKG_CFLAGS) $(SRCS) -o $@ $(PKG_LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean
