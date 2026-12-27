CC ?= gcc
PKGS = gtk+-3.0 gstreamer-1.0 libavformat libavcodec libavutil
CFLAGS ?= -O2 -Wall -Wextra
PREFIX ?= /usr/local

melodeck: src/main.c src/library.c src/library.h src/icon_data.h
	$(CC) $(CFLAGS) $(shell pkg-config --cflags $(PKGS)) src/main.c src/library.c -o $@ $(shell pkg-config --libs $(PKGS))

# the icon, built into the program
src/icon_data.h: icons/melodeck.svg
	{ echo 'static const char ICON_SVG[] ='; sed 's/"/\\"/g; s/.*/"&\\n"/' $<; echo ';'; } > $@

install: melodeck
	install -Dm755 melodeck $(DESTDIR)$(PREFIX)/bin/melodeck
	install -Dm644 melodeck.desktop $(DESTDIR)$(PREFIX)/share/applications/melodeck.desktop
	install -Dm644 icons/melodeck.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/melodeck.svg
	-gtk-update-icon-cache -f -t $(DESTDIR)$(PREFIX)/share/icons/hicolor

# for your user only (no sudo); the menu entry points at the full program path
USERDATA = $(HOME)/.local/share

install-user: melodeck
	install -Dm755 melodeck "$(HOME)/.local/bin/melodeck"
	install -Dm644 icons/melodeck.svg "$(USERDATA)/icons/hicolor/scalable/apps/melodeck.svg"
	mkdir -p "$(USERDATA)/applications"
	sed 's|^Exec=.*|Exec="$(HOME)/.local/bin/melodeck"|' melodeck.desktop > "$(USERDATA)/applications/melodeck.desktop"
	-update-desktop-database "$(USERDATA)/applications"
	-touch "$(USERDATA)/icons/hicolor"

clean:
	rm -f melodeck src/icon_data.h

.PHONY: install install-user clean
