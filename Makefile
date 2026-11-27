# KoXide unified build system (Linux / LXC 212 toolchain)
CC      ?= gcc
SCANNER ?= wayland-scanner
CFLAGS  ?= -O2 -Wall -Wextra
BUILD   ?= build
GEN     := $(BUILD)/gen

DRM_CFLAGS := $(shell pkg-config --cflags libdrm)
DRM_LIBS   := $(shell pkg-config --libs libdrm)
ZLIB_LIBS  := $(shell pkg-config --libs zlib)
X11_CFLAGS := $(shell pkg-config --cflags x11 xext xdamage gbm libdrm)
X11_LIBS   := $(shell pkg-config --libs x11 xext xdamage gbm libdrm)
XTST_LIBS  := $(shell pkg-config --libs x11 xtst)
WL_CFLAGS  := $(shell pkg-config --cflags wayland-client libdrm)
WL_LIBS    := $(shell pkg-config --libs wayland-client libdrm)

XDG_SHELL_XML ?= /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml

ALL_BINS := \
	$(BUILD)/libkoxide-panel.so \
	$(BUILD)/koxide-ctl \
	$(BUILD)/koxide-setup \
	$(BUILD)/koxide-check \
	$(BUILD)/kx-xvfb \
	$(BUILD)/kx-xorg \
	$(BUILD)/kx-xinject \
	$(BUILD)/wl-present \
	$(BUILD)/wl-inject \
	$(BUILD)/kx-fpsprobe \
	$(BUILD)/kx-vblank \
	$(BUILD)/kx-fake-agent

.PHONY: all clean kodi x wayland tools

all: $(ALL_BINS)

kodi: $(BUILD)/libkoxide-panel.so $(BUILD)/koxide-ctl $(BUILD)/koxide-setup $(BUILD)/koxide-check
x: $(BUILD)/kx-xvfb $(BUILD)/kx-xorg $(BUILD)/kx-xinject
wayland: $(BUILD)/wl-present $(BUILD)/wl-inject
tools: $(BUILD)/kx-fpsprobe $(BUILD)/kx-vblank $(BUILD)/kx-fake-agent

$(BUILD) $(GEN):
	mkdir -p $@

# Wayland protocol generation
$(GEN)/export-dmabuf-unstable-v1-client.h: lab/wayland/export.xml | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/export-dmabuf-unstable-v1-protocol.c: lab/wayland/export.xml | $(GEN)
	$(SCANNER) private-code $< $@

$(GEN)/virtual-pointer-unstable-v1-client.h: lab/wayland/vp.xml | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/virtual-pointer-unstable-v1-protocol.c: lab/wayland/vp.xml | $(GEN)
	$(SCANNER) private-code $< $@

$(GEN)/xdg-shell-client.h: $(XDG_SHELL_XML) | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/xdg-shell-protocol.c: $(XDG_SHELL_XML) | $(GEN)
	$(SCANNER) private-code $< $@

$(GEN)/layer-shell-client.h: lab/wayland/layer-shell.xml $(GEN)/xdg-shell-client.h | $(GEN)
	$(SCANNER) client-header $< $@
$(GEN)/layer-shell-protocol.c: lab/wayland/layer-shell.xml | $(GEN)
	$(SCANNER) private-code $< $@

# Kodi shim & tools
$(BUILD)/libkoxide-panel.so: src/panelhook.c src/koxide/control_proto.h src/koxide/koxide_conf.h src/koxide/koxide_text.h | $(BUILD)
	$(CC) $(CFLAGS) -shared -fPIC -Isrc/koxide $(DRM_CFLAGS) -o $@ src/panelhook.c $(DRM_LIBS) $(ZLIB_LIBS) -ldl -lpthread -lm

$(BUILD)/koxide-ctl: src/koxide/koxide-ctl.c src/koxide/control_proto.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide -o $@ $<

$(BUILD)/koxide-setup: src/koxide/koxide-setup.c src/koxide/koxide_text.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide $(DRM_CFLAGS) -o $@ $< $(DRM_LIBS)

$(BUILD)/koxide-check: src/koxide/koxide-check.c src/koxide/koxide_conf.h src/koxide/koxide_text.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide $(DRM_CFLAGS) -o $@ $< $(DRM_LIBS)

# X11 backends
$(BUILD)/kx-xvfb: src/koxide/kx-xvfb.c src/koxide/kx_lease.h src/koxide/control_proto.h src/koxide/koxide_text.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide $(X11_CFLAGS) -o $@ $< $(X11_LIBS)

$(BUILD)/kx-xorg: src/koxide/kx-xorg.c src/koxide/kx_lease.h src/koxide/control_proto.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide -o $@ $<

$(BUILD)/kx-xinject: src/koxide/kx-xinject.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $< $(XTST_LIBS)

# Wayland presenter & touch injector
$(BUILD)/wl-present: lab/wayland/wl-present.c lab/wayland/osd.c lab/wayland/osd.h \
                     src/koxide/control_proto.h src/koxide/koxide_text.h \
                     $(GEN)/export-dmabuf-unstable-v1-client.h $(GEN)/export-dmabuf-unstable-v1-protocol.c \
                     $(GEN)/layer-shell-client.h $(GEN)/layer-shell-protocol.c \
                     $(GEN)/xdg-shell-client.h $(GEN)/xdg-shell-protocol.c | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide -Ilab/wayland -I$(GEN) $(WL_CFLAGS) -o $@ \
		lab/wayland/wl-present.c lab/wayland/osd.c \
		$(GEN)/export-dmabuf-unstable-v1-protocol.c \
		$(GEN)/layer-shell-protocol.c \
		$(GEN)/xdg-shell-protocol.c $(WL_LIBS)

$(BUILD)/wl-inject: lab/wayland/wl-inject.c \
                    $(GEN)/virtual-pointer-unstable-v1-client.h $(GEN)/virtual-pointer-unstable-v1-protocol.c | $(BUILD)
	$(CC) $(CFLAGS) -I$(GEN) $(WL_CFLAGS) -o $@ \
		lab/wayland/wl-inject.c $(GEN)/virtual-pointer-unstable-v1-protocol.c $(WL_LIBS)

# Diagnostic & test tools
$(BUILD)/kx-fpsprobe: lab/lease/kx-fpsprobe.c | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $< $(shell pkg-config --libs x11 xdamage)

$(BUILD)/kx-vblank: lab/lease/kx-vblank.c | $(BUILD)
	$(CC) $(CFLAGS) $(DRM_CFLAGS) -o $@ $< $(DRM_LIBS)

$(BUILD)/kx-fake-agent: lab/lease/kx-fake-agent.c src/koxide/control_proto.h | $(BUILD)
	$(CC) $(CFLAGS) -Isrc/koxide -o $@ $<

clean:
	rm -rf $(BUILD)
