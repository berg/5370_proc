#
# HP 5370 processor replacement board (v3, BeagleBone Black) -- hp5370d
#
# Builds natively on the Beagle, or cross-compiles on a PC:
#     make                                      # on the Beagle
#     make CROSS_COMPILE=arm-linux-gnueabihf-   # on a PC (or build in a container: see ../../build/)
#     sudo make install                         # on the Beagle: install, set up overlay + uEnv.txt, enable service
#     make help                                 # everything else
#
# Outputs go to build/. Nothing depends on which machine runs make, except "install".
# (Note: no trailing comments on variable lines below; make would keep the spaces before the '#'.)

VERSION_MAJ := 3
VERSION_MIN := 6
VERSION := $(VERSION_MAJ).$(VERSION_MIN)

# HP5370A, HP5370B or HP5359A (selects the ROM image)
INSTRUMENT ?= HP5370B

# ---- toolchain -------------------------------------------------------------------------------

CROSS_COMPILE ?=
CC := $(CROSS_COMPILE)gcc
# compiler for the PRU assembler, which runs on the build machine
HOSTCC ?= cc
CPP ?= cpp
DTC ?= dtc
PERL ?= perl

CFLAGS ?= -O3
DEBUG_CFLAGS ?= -O0 -g
CPPFLAGS += -MMD -MP
LDLIBS += -lpthread

# ---- install locations ---------------------------------------------------------------------------

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
# PRU firmware, overlays, setup scripts
LIBDIR ?= $(PREFIX)/lib/hp5370d
# packages use /usr/lib/systemd/system
UNITDIR ?= /etc/systemd/system
# where hp5370d keeps .5370.config and key profiles
ROOT_DIR ?= /root
# DIST_DEBIAN or DIST_ANGSTROM: how the front-panel "halt" behaves
DIST ?= DIST_DEBIAN
DESTDIR ?=

# ---- sources -------------------------------------------------------------------------------------

# one build directory per target (e.g. build/arm-linux-gnueabihf), so native and cross builds never mix
TARGET := $(shell $(CC) -dumpmachine)
B := build/$(TARGET)
SRCDIRS := . 5370 6800 arch arch/sitara pru support user web pkgs/mongoose
SRCS := $(filter-out web/embedded_data.c,$(wildcard $(addsuffix /*.c,$(SRCDIRS))))
INCLUDES := $(addprefix -I,$(SRCDIRS))

DEFS := -D$(INSTRUMENT) -DSETUP_TIME_NUTS_PCB_V3 -DARCH_INCLUDE=\"sitara.h\" -DAM3359 \
	-DCHIP_INCLUDE=\"AM3359.h\" -DPCB_NAME=\"TIME-NUTS_PCB\" \
	-DFIRMWARE_VER_MAJ=$(VERSION_MAJ) -DFIRMWARE_VER_MIN=$(VERSION_MIN) \
	-DROOT_DIR=\"$(ROOT_DIR)\" -D$(DIST) \
	-DPRU_FIRMWARE=\"$(LIBDIR)/pru_realtime.bin\" -DPRU_FIRMWARE_DEV=\"$(B)/pru_realtime.bin\"
# -fcommon: several headers define (rather than declare) globals; gcc >= 10 defaults to -fno-common
APP_CFLAGS := -fcommon $(INCLUDES) $(DEFS)

REL_OBJS := $(patsubst %.c,$(B)/obj/release/%.o,$(SRCS)) $(B)/obj/release/web/embedded_data.o
DBG_OBJS := $(patsubst %.c,$(B)/obj/debug/%.o,$(SRCS)) $(B)/obj/debug/web/embedded_data.o

OVERLAY := BB-HP5370-00A0
DTBOS := $(B)/$(OVERLAY)-cells1.dtbo $(B)/$(OVERLAY)-cells2.dtbo
GENERATED := $(B)/hp5370d.service $(B)/hp5370-setup

# ---- main targets --------------------------------------------------------------------------------

.PHONY: all debug overlays help
all: $(B)/hp5370d $(B)/pru_realtime.bin $(DTBOS) $(GENERATED)
debug: $(B)/hp5370d-debug $(B)/pru_realtime.bin

$(B)/hp5370d: $(REL_OBJS)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

# interpreter with debugging and instruction tracing enabled
$(B)/hp5370d-debug: $(DBG_OBJS)
	$(CC) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(B)/obj/release/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

$(B)/obj/debug/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(DEBUG_CFLAGS) -DDEBUG -DINSN_TRACE $(APP_CFLAGS) -c -o $@ $<

$(B)/obj/%/web/embedded_data.o: $(B)/web/embedded_data.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(APP_CFLAGS) -c -o $@ $<

# web UI files compiled into the binary
$(B)/web/embedded_data.c: web/5370.html web/5370.js web/mkdata.pl
	@mkdir -p $(dir $@)
	cd web && $(PERL) mkdata.pl 5370.html 5370.js > $(abspath $@)

# PRU firmware, assembled by the bundled TI assembler built for the build machine
$(B)/host/pasm: $(wildcard pru/pasm/*.c pru/pasm/*.h)
	@mkdir -p $(dir $@)
	$(HOSTCC) -O2 -D_UNIX_ -Ipru/pasm $(filter %.c,$^) -o $@

$(B)/pru_realtime.bin: pru/pru_realtime.p pru/pru_realtime.h pru/pru_realtime.hp arch/sitara/bus.h \
		arch/sitara/sitara.h 5370/5370_regs.h $(B)/host/pasm
	cd pru && $(abspath $(B)/host/pasm) -V3 -b -L -l -D_PASM_ -DSETUP_TIME_NUTS_PCB_V3 pru_realtime.p \
		$(abspath $(B)/pru_realtime) > /dev/null

# pinmux overlay in both device tree pin formats: 5.10-ti kernels (#pinctrl-cells = 1), 6.x (= 2)
overlays: $(DTBOS)
$(B)/$(OVERLAY)-cells%.dtbo: unix_env/$(OVERLAY).dts unix_env/mk-overlay.sh
	@mkdir -p $(B)
	CPP="$(CPP)" DTC="$(DTC)" sh unix_env/mk-overlay.sh $< $@ $*

$(B)/hp5370d.service: unix_env/hp5370d.service.in
	@mkdir -p $(B)
	sed 's#@BINDIR@#$(BINDIR)#g' $< > $@

$(B)/hp5370-setup: unix_env/hp5370-setup.sh.in
	@mkdir -p $(B)
	sed 's#@LIBDIR@#$(LIBDIR)#g; s#@UNITDIR@#$(UNITDIR)#g' $< > $@
	chmod +x $@

# example client for HP-IB-over-TCP binary transfers (runs on a PC)
$(B)/hpib-client: 5370/hpib_client.c support/misc.c support/net.c
	@mkdir -p $(B)
	$(CC) $(CFLAGS) -DCLIENT_SIDE $(APP_CFLAGS) $^ $(LDLIBS) -o $@

-include $(REL_OBJS:.o=.d) $(DBG_OBJS:.o=.d)

# ---- install -------------------------------------------------------------------------------------

# 3.8-kernel images (Angstrom, Debian 7) load overlays at runtime through bone_capemgr;
# everything newer has U-Boot load them from /boot/uEnv.txt.
LEGACY_CAPEMGR := $(wildcard /sys/devices/bone_capemgr.*)

.PHONY: install install-files setup uninstall
# files only; DESTDIR-friendly, changes nothing on the running system (used for packaging)
install-files: all
	install -D -m 0755 $(B)/hp5370d $(DESTDIR)$(BINDIR)/hp5370d
	install -D -m 0644 $(B)/pru_realtime.bin $(DESTDIR)$(LIBDIR)/pru_realtime.bin
	install -D -m 0644 -t $(DESTDIR)$(LIBDIR) $(DTBOS)
	install -D -m 0755 unix_env/uenv-setup.sh $(DESTDIR)$(LIBDIR)/uenv-setup.sh
	install -D -m 0755 $(B)/hp5370-setup $(DESTDIR)$(LIBDIR)/hp5370-setup
	install -D -m 0644 $(B)/hp5370d.service $(DESTDIR)$(UNITDIR)/hp5370d.service

ifeq ($(LEGACY_CAPEMGR),)
# hook into the running system: overlay, uEnv.txt, enable the service
setup:
	$(LIBDIR)/hp5370-setup
	-systemctl disable lightdm.service 2>/dev/null
	@echo
	@echo "hp5370d $(VERSION) installed. If /boot/uEnv.txt was changed above, reboot to load the overlay."
else
setup:
	install -D -m 0755 unix_env/hp5370d /etc/init.d/hp5370d
	install -D -m 0644 unix_env/hp5370d.service /etc/systemd/system/hp5370d.service
	install -D -m 0644 unix_env/cape-bone-5370-00A0.dts /lib/firmware/cape-bone-5370-00A0.dts
	install -D -m 0644 unix_env/cape-bone-5370-P-00A0.dts /lib/firmware/cape-bone-5370-P-00A0.dts
	systemctl enable hp5370d.service
	-update-rc.d lightdm disable
endif

install: install-files setup

uninstall:
	-systemctl disable --now hp5370d.service
	rm -f $(DESTDIR)$(BINDIR)/hp5370d $(DESTDIR)$(UNITDIR)/hp5370d.service /lib/firmware/$(OVERLAY).dtbo
	rm -rf $(DESTDIR)$(LIBDIR)
	@echo "/boot/uEnv.txt was left alone; the original is saved as /boot/uEnv.txt.pre-5370"

# ---- running it ----------------------------------------------------------------------------------

.PHONY: start stop restart status log enable disable
start stop restart status enable disable:
	systemctl $@ hp5370d.service
log:
	journalctl -b -u hp5370d.service

# ---- hardware emulator (runs hp5370d on a PC with no Beagle or 5370, see emu/README.md) ----------

EMU_SRC := emu/emu.c emu/pru.c emu/hp5370.c
.PHONY: emu emu-check
emu: $(B)/libemu5370.so
$(B)/libemu5370.so: $(EMU_SRC) emu/pru.h emu/hp5370.h
	@mkdir -p $(B)
	$(CC) -shared -fPIC -O2 -Wall -pthread -o $@ $(EMU_SRC) -lm

$(B)/check_pru_decode: emu/check_pru_decode.c emu/pru.c emu/pru.h
	@mkdir -p $(B)
	$(HOSTCC) -O2 -Iemu -o $@ emu/check_pru_decode.c emu/pru.c

emu-check: $(B)/hp5370d $(B)/pru_realtime.bin $(B)/libemu5370.so $(B)/check_pru_decode
	$(B)/check_pru_decode $(B)/pru_realtime.bin $(B)/pru_realtime.lst
	EMU_BUILD=$(B) emu/scenarios.sh

# ---- misc ----------------------------------------------------------------------------------------

.PHONY: clean distclean version builddir
clean:
	rm -rf $(B) emu.sock emu.out emu-root

distclean:
	rm -rf build emu.sock emu.out emu-root

version:
	@echo $(VERSION)

builddir:
	@echo $(B)

help:
	@echo "targets:"
	@echo "  all (default)    $(B)/hp5370d, PRU firmware, overlays, service + setup script"
	@echo "  debug            $(B)/hp5370d-debug (instruction tracing, extra checks)"
	@echo "  install          install-files + setup (run on the Beagle as root)"
	@echo "  clean / distclean  remove this target's build dir / all build dirs"
	@echo "  install-files    files only, honours DESTDIR/PREFIX (for packaging)"
	@echo "  uninstall        remove what install put in place (uEnv.txt is left alone)"
	@echo "  start stop restart status enable disable log    control the service"
	@echo "  emu emu-check    PC hardware emulator and its tests"
	@echo "  $(B)/hpib-client  example HP-IB-over-TCP client"
	@echo "variables: CROSS_COMPILE HOSTCC CFLAGS PREFIX BINDIR LIBDIR UNITDIR ROOT_DIR INSTRUMENT DESTDIR"
