PREFIX ?= /usr
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner
PKGS = sdl3 wayland-client cairo xkbcommon
CFLAGS ?= -O2
override CFLAGS += -std=gnu23 -Wall -Wextra $(shell $(PKG_CONFIG) --cflags $(PKGS))
override LDLIBS += $(shell $(PKG_CONFIG) --libs $(PKGS))
XDG_SHELL = $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)/stable/xdg-shell/xdg-shell.xml
PROTOCOLS = wlr-layer-shell-unstable-v1 wlr-virtual-pointer-unstable-v1 virtual-keyboard-unstable-v1 xdg-shell
HEADERS = $(PROTOCOLS:%=%-protocol.h)
SOURCES = $(PROTOCOLS:%=%-protocol.c)

tinyhat-onscreen: tinyhat-onscreen.c $(HEADERS) $(SOURCES)
	$(CC) $(CPPFLAGS) $(CFLAGS) -I. -o $@ tinyhat-onscreen.c $(SOURCES) $(LDFLAGS) $(LDLIBS)

xdg-shell-protocol.h:
	$(WAYLAND_SCANNER) client-header $(XDG_SHELL) $@

xdg-shell-protocol.c:
	$(WAYLAND_SCANNER) private-code $(XDG_SHELL) $@

%-protocol.h: protocols/%.xml
	$(WAYLAND_SCANNER) client-header $< $@

%-protocol.c: protocols/%.xml
	$(WAYLAND_SCANNER) private-code $< $@

install: tinyhat-onscreen
	install -Dm755 tinyhat-onscreen $(DESTDIR)$(PREFIX)/bin/tinyhat-onscreen

clean:
	rm -f tinyhat-onscreen $(HEADERS) $(SOURCES)

.PHONY: install clean
