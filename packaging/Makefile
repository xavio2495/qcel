# Builds and installs qcel for QNX 8.0: the production server (no test hooks), libqcel, its header,
# qcel-ctl and qcel-confine. Natively on a QNX target (CC=cc, AR=ar) as an APKBUILD does, or cross:
#   make CC="qcc -Vgcc_ntox86_64" AR=ntox86_64-ar DESTDIR=/tmp/stage install
CC ?= cc
AR ?= ar
PREFIX ?= /usr
DESTDIR ?=
B ?= build
R = ..
CFLAGS = -std=gnu11 -Wall -Wextra -Werror -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2
SOVER = 1

all: $(B)/qcel-server $(B)/libqcel.so.$(SOVER) $(B)/libqcel.a $(B)/qcel-ctl $(B)/qcel-confine

$(B)/qcel-server: FORCE
	@mkdir -p $(B)
	$(MAKE) -C $(R)/server QCC="$(CC)" BUILD=$(abspath $(B))/server
	cp $(B)/server/qcel-server $@

$(B)/libqcel.so.$(SOVER): $(R)/lib/libqcel.c $(R)/lib/include/qcel/qcel.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -fPIC -shared -Wl,-soname,libqcel.so.$(SOVER) -o $@ $<

$(B)/libqcel.a: $(R)/lib/libqcel.c $(R)/lib/include/qcel/qcel.h
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -c -o $(B)/libqcel.o $<
	$(AR) rcs $@ $(B)/libqcel.o

$(B)/qcel-ctl: $(R)/tools/qcel-ctl.c $(R)/lib/libqcel.c
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ $<

$(B)/qcel-confine: $(R)/confine/qnx/main.c $(R)/confine/qnx/launch.c $(wildcard $(R)/confine/*.c $(R)/confine/*.h)
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -o $@ $(R)/confine/qnx/main.c $(R)/confine/qnx/launch.c \
	    $(R)/confine/manifest.c $(R)/confine/plan.c $(R)/confine/facts.c $(R)/confine/mcfg.c $(R)/confine/stamp.c $(R)/confine/sha256.c -lpci -lsecpol

install: all
	install -d $(DESTDIR)$(PREFIX)/sbin $(DESTDIR)$(PREFIX)/bin $(DESTDIR)$(PREFIX)/lib $(DESTDIR)$(PREFIX)/include/qcel
	install -m 0755 $(B)/qcel-server $(B)/qcel-confine $(DESTDIR)$(PREFIX)/sbin/
	install -m 0755 $(B)/qcel-ctl $(DESTDIR)$(PREFIX)/bin/
	install -m 0755 $(B)/libqcel.so.$(SOVER) $(DESTDIR)$(PREFIX)/lib/
	ln -sf libqcel.so.$(SOVER) $(DESTDIR)$(PREFIX)/lib/libqcel.so
	install -m 0644 $(B)/libqcel.a $(DESTDIR)$(PREFIX)/lib/
	install -m 0644 $(R)/lib/include/qcel/qcel.h $(DESTDIR)$(PREFIX)/include/qcel/

clean:
	rm -rf $(B)

FORCE:
.PHONY: all install clean FORCE
