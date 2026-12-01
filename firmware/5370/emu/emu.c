// Hardware emulator for the 5370 processor board, loaded into the unmodified hp5370d app with LD_PRELOAD.
//
// It fakes the kernel interfaces the app uses (/dev/mem, /dev/uio0 and the uio_pruss sysfs files)
// and backs them with models of the AM335x pieces the app touches:
//   - PRCM (module clocks, timer4 clock mux), pinmux, timer4, GPIO0-3, PRU-ICSS (RAMs, control, CFG)
//   - a PRU core that executes the app's real pru_realtime.bin
//   - the board wiring: BeagleBone header pins -> 74LVC4245 transceiver -> 5370 bus
//   - the HP 5370 itself (hp5370.c)
//
// Electrical/configuration mistakes the real hardware would punish are reported, e.g. pads not
// muxed as expected, bus contention, accessing gated modules, PRU OCP master port left disabled.
//
// Environment:
//   EMU_PINMUX=file   pad values ("0xOFFSET 0xVALUE" per line, offsets relative to the pinmux base
//                     0x800). Default: AM335x reset state, i.e. as if the overlay was NOT loaded.
//   EMU_SOCK=path     control socket (default ./emu.sock), see emu/emuctl.py
//   EMU_ROOT=dir      where the app's /root files go (default ./emu-root)
//   EMU_TTY=path      what the app's /dev/tty open gets (default /dev/null)
//   EMU_LOG=file      event log (default stderr)
//   EMU_NO_UIO=1      pretend uio_pruss isn't loaded
//   EMU_TIMER4_CLKSEL=n  initial timer4 clock mux (default 1 = CLK_M_OSC)
//   EMU_TRACE=1       log every 5370 bus cycle
//   EMU_WATCH=1       log changes to the PRU command words (debugging the app<->PRU protocol)
//   EMU_SWITCHES=n    rear-panel switch register (default 0xff; 0 = all down = self-test)

// We define both open() and open64() etc. ourselves, so don't let glibc alias one to the other
// (Debian armhf defaults to 64-bit off_t/time_t, which turns open into open64).
#undef _FILE_OFFSET_BITS
#undef _TIME_BITS
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <regex.h>
#include <sched.h>

#include "pru.h"
#include "hp5370.h"

// ---------------------------------------------------------------------------------------------
// logging

static FILE *logf_;
static uint64_t t0_us;
static pthread_mutex_t emu_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int lock_waiters;	// other threads waiting for emu_lock; the emulator loop yields to them

static void lock_other(void) { __atomic_add_fetch(&lock_waiters, 1, __ATOMIC_SEQ_CST); pthread_mutex_lock(&emu_lock); }
static void unlock_other(void) { pthread_mutex_unlock(&emu_lock); __atomic_sub_fetch(&lock_waiters, 1, __ATOMIC_SEQ_CST); }

static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t) ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;

static void elog(const char *fmt, ...)
{
	va_list ap;
	uint64_t t = now_us() - t0_us;
	pthread_mutex_lock(&log_lock);
	fprintf(logf_, "[emu %4llu.%03llu] ", (unsigned long long) (t / 1000000), (unsigned long long) (t / 1000 % 1000));
	va_start(ap, fmt);
	vfprintf(logf_, fmt, ap);
	va_end(ap);
	fputc('\n', logf_);
	fflush(logf_);
	pthread_mutex_unlock(&log_lock);
}

// report a problem once per distinct message (with a count kept)
#define N_PROBLEMS 64
static struct { char msg[160]; unsigned count; } problems[N_PROBLEMS];
static unsigned n_problems;

static void problem(const char *fmt, ...)
{
	char m[160];
	va_list ap;
	unsigned i;
	va_start(ap, fmt);
	vsnprintf(m, sizeof m, fmt, ap);
	va_end(ap);
	for (i = 0; i < n_problems; i++)
		if (!strcmp(problems[i].msg, m)) { problems[i].count++; return; }
	if (n_problems < N_PROBLEMS) { strcpy(problems[n_problems].msg, m); problems[n_problems++].count = 1; }
	elog("PROBLEM: %s", m);
}

// ---------------------------------------------------------------------------------------------
// physical memory regions

typedef struct { uint32_t phys, size; volatile uint32_t *mem; const char *name; } region_t;
enum { RG_PRCM, RG_CTRL, RG_TIMER4, RG_GPIO0, RG_GPIO1, RG_GPIO2, RG_GPIO3, RG_PRUSS, N_RG };
static region_t rg[N_RG] = {
	[RG_PRCM]   = { 0x44e00000, 0x1000,  0, "prcm" },
	[RG_CTRL]   = { 0x44e10000, 0x2000,  0, "control module" },
	[RG_TIMER4] = { 0x48044000, 0x1000,  0, "timer4" },
	[RG_GPIO0]  = { 0x44e07000, 0x1000,  0, "gpio0" },
	[RG_GPIO1]  = { 0x4804c000, 0x1000,  0, "gpio1" },
	[RG_GPIO2]  = { 0x481ac000, 0x1000,  0, "gpio2" },
	[RG_GPIO3]  = { 0x481ae000, 0x1000,  0, "gpio3" },
	[RG_PRUSS]  = { 0x4a300000, 0x80000, 0, "pruss" },
};
#define REG(r, off) (rg[r].mem[(off) >> 2])

// PRCM
#define CM_PER_TIMER4	0x088
#define CM_PER_GPIO1	0x0ac
#define CM_PER_GPIO2	0x0b0
#define CM_PER_GPIO3	0x0b4
#define CM_PER_PRUSS	0x0e8
#define CM_WKUP_GPIO0	0x408
#define CLKSEL_TIMER4	0x510
static const uint32_t gpio_clkctrl[4] = { CM_WKUP_GPIO0, CM_PER_GPIO1, CM_PER_GPIO2, CM_PER_GPIO3 };

// GPIO
#define G_OE	0x134
#define G_IN	0x138
#define G_OUT	0x13c
#define G_CLR	0x190
#define G_SET	0x194

// timer
#define T_TCLR	0x38
#define T_TCRR	0x3c
#define T_TLDR	0x40
#define TCLR_ST		(1 << 0)
#define TCLR_SCPWM	(1 << 7)

// PRU-ICSS offsets
#define PRU0_CTRL	0x22000
#define PRU0_IRAM	0x34000
#define PRUSS_CFG	0x26000
#define INTC_REV	0x20000

// ---------------------------------------------------------------------------------------------
// board wiring: BeagleBone header pin -> pad, GPIO bank/bit -> 5370 bus signal
// (from the BBB System Reference Manual header tables; independent of the app's bus.h)

enum sig {
	S_LA0, S_LA1, S_LA2, S_LA3, S_LA4, S_LA5, S_LA6,
	S_LD0, S_LD1, S_LD2, S_LD3, S_LD4, S_LD5, S_LD6, S_LD7,
	S_LRW, S_LVMA, S_LRST, S_LIRQ, S_LNMI, S_OE, S_DIR, S_CLK, N_SIG
};
typedef struct { const char *hdr; uint16_t pad; uint8_t bank, bit; enum sig sig; uint8_t mode; } pin_t;
static const pin_t pins[N_SIG] = {
	{ "P8_07", 0x090, 2,  2, S_CLK,  2 },	// timer4 output
	{ "P8_10", 0x098, 2,  4, S_LD7,  7 },
	{ "P8_11", 0x034, 1, 13, S_LD6,  7 },
	{ "P8_12", 0x030, 1, 12, S_LD5,  7 },
	{ "P8_13", 0x024, 0, 23, S_LD4,  7 },
	{ "P8_14", 0x028, 0, 26, S_LD3,  7 },
	{ "P8_15", 0x03c, 1, 15, S_LD2,  7 },
	{ "P8_16", 0x038, 1, 14, S_LD1,  7 },
	{ "P8_17", 0x02c, 0, 27, S_LD0,  7 },
	{ "P8_18", 0x08c, 2,  1, S_OE,   7 },
	{ "P8_19", 0x020, 0, 22, S_DIR,  7 },
	{ "P8_26", 0x07c, 1, 29, S_LVMA, 7 },
	{ "P9_11", 0x070, 0, 30, S_LRST, 7 },
	{ "P9_16", 0x04c, 1, 19, S_LNMI, 7 },
	{ "P9_17", 0x15c, 0,  5, S_LIRQ, 7 },
	{ "P9_18", 0x158, 0,  4, S_LRW,  7 },
	{ "P9_21", 0x154, 0,  3, S_LA6,  7 },
	{ "P9_22", 0x150, 0,  2, S_LA5,  7 },
	{ "P9_23", 0x044, 1, 17, S_LA4,  7 },
	{ "P9_24", 0x184, 0, 15, S_LA3,  7 },
	{ "P9_26", 0x180, 0, 14, S_LA2,  7 },
	{ "P9_27", 0x1a4, 3, 19, S_LA1,  7 },
	{ "P9_30", 0x198, 3, 16, S_LA0,  7 },
};
static const char *sig_name[N_SIG] = {
	"LA0","LA1","LA2","LA3","LA4","LA5","LA6","LD0","LD1","LD2","LD3","LD4","LD5","LD6","LD7",
	"LRW","LVMA","LRST","LIRQ","LNMI","OE","DIR","CLK" };

static int sig_pin[N_SIG];		// signal -> index in pins[]

static uint32_t pad_val(uint16_t pad) { return REG(RG_CTRL, 0x800 + pad); }

// ---------------------------------------------------------------------------------------------
// bus/board state

static struct {
	bool clk;				// current BUS_CLK level
	bool cycle;				// clock asserted with VMA: a 5370 bus cycle is in progress
	bool cycle_read;
	uint8_t cycle_addr;
	bool b_driving;			// 5370 drives the data bus (read cycle)
	uint8_t b_data;			// data (true sense) driven by the 5370
	bool irq, nmi;
	uint32_t last_tclr_seen;
	uint64_t reads, writes;
	bool trace;
} bb;

static bool pin_level[N_SIG];

// level of a BBB GPIO-side pin as seen at the pad
static int gpio_pin_drive(int i, bool *driven)
{
	const pin_t *p = &pins[i];
	uint32_t pv = pad_val(p->pad);
	*driven = false;
	if ((pv & 7) == 7) {
		uint32_t oe = REG(RG_GPIO0 + p->bank, G_OE);
		if (!(oe & (1u << p->bit))) {
			*driven = true;
			return (REG(RG_GPIO0 + p->bank, G_OUT) >> p->bit) & 1;
		}
	}
	// not driven by us: pull resistor (bit3 = pull disable, bit4 = pull-up)
	if (pv & 0x08) return -1;			// floating
	return (pv & 0x10) ? 1 : 0;
}

static bool level_of(enum sig s, int floating_default)
{
	bool driven;
	int v;
	const pin_t *p = &pins[sig_pin[s]];
	uint32_t pv = pad_val(p->pad);

	if (s == S_CLK) {
		if ((pv & 7) != 2) { problem("%s (%s) pad 0x%03x = 0x%02x: not muxed to timer4, 5370 bus clock is dead",
			p->hdr, sig_name[s], p->pad, pv); return false; }
		return bb.clk;
	}
	if ((pv & 7) != p->mode) {
		problem("%s (%s) pad 0x%03x = 0x%02x: mode %d, should be %d (GPIO)", p->hdr, sig_name[s], p->pad, pv, pv & 7, p->mode);
	}
	v = gpio_pin_drive(sig_pin[s], &driven);
	if (v < 0) return floating_default;
	return v;
}

// recompute all pin levels and the GPIO DATAIN registers
static void pins_update(void)
{
	int i, b;
	bool xcvr_on, dir_read;
	uint32_t datain[4];

	for (b = 0; b < 4; b++)		// pins not on our list: outputs read back, inputs read 0
		datain[b] = REG(RG_GPIO0 + b, G_OUT) & ~REG(RG_GPIO0 + b, G_OE);

	for (i = S_LA0; i <= S_LA6; i++) pin_level[i] = level_of(i, 1);
	pin_level[S_LRW] = level_of(S_LRW, 1);
	pin_level[S_LVMA] = level_of(S_LVMA, 1);
	pin_level[S_LRST] = level_of(S_LRST, 1);
	pin_level[S_OE] = level_of(S_OE, 1);
	pin_level[S_DIR] = level_of(S_DIR, 1);
	pin_level[S_CLK] = level_of(S_CLK, 0);

	xcvr_on = !pin_level[S_OE];
	dir_read = pin_level[S_DIR];

	// data lines: A side = BeagleBone, B side = 5370 bus (active low LDn, pulled up on the 5370 side)
	for (i = 0; i < 8; i++) {
		enum sig s = S_LD0 + i;
		const pin_t *p = &pins[sig_pin[s]];
		bool driven;
		int a = gpio_pin_drive(sig_pin[s], &driven);
		int bside = bb.b_driving ? !((bb.b_data >> i) & 1) : 1;
		int level;

		if (xcvr_on && dir_read) {
			if (driven) problem("bus contention: %s driven by BeagleBone while transceiver drives it (DIR=read)", sig_name[s]);
			level = bside;
		} else {
			if (xcvr_on && bb.b_driving)
				problem("bus contention: 5370 drives %s while transceiver DIR=write", sig_name[s]);
			level = (a < 0) ? 1 : a;
		}
		pin_level[s] = level;
		if ((pad_val(p->pad) & 7) == 7 && (pad_val(p->pad) & 0x20)) {
			if (level) datain[p->bank] |= 1u << p->bit; else datain[p->bank] &= ~(1u << p->bit);
		} else if (dir_read && xcvr_on && bb.b_driving && (pad_val(p->pad) & 7) == 7) {
			problem("%s pad 0x%03x = 0x%02x: receiver disabled, reads of the data bus return 0", p->hdr, p->pad, pad_val(p->pad));
			datain[p->bank] &= ~(1u << p->bit);
		}
	}

	// interrupt inputs (active low, pulled up on the 5370 side)
	pin_level[S_LIRQ] = !bb.irq;
	pin_level[S_LNMI] = !bb.nmi;
	for (i = S_LIRQ; i <= S_LNMI; i++) {
		const pin_t *p = &pins[sig_pin[i]];
		uint32_t pv = pad_val(p->pad);
		if ((pv & 7) == 7 && (pv & 0x20)) {
			if (pin_level[i]) datain[p->bank] |= 1u << p->bit; else datain[p->bank] &= ~(1u << p->bit);
		}
	}

	for (b = 0; b < 4; b++) REG(RG_GPIO0 + b, G_IN) = datain[b];
	hp_set_reset(!pin_level[S_LRST]);
}

static uint8_t bus_addr(void)
{
	uint8_t a = 0;
	int i;
	for (i = 0; i < 7; i++) if (!pin_level[S_LA0 + i]) a |= 1 << i;	// address lines are active low
	return a;
}

static uint8_t bus_wdata(void)
{
	uint8_t d = 0;
	int i;
	for (i = 0; i < 8; i++) if (!pin_level[S_LD0 + i]) d |= 1 << i;
	return d;
}

// BUS_CLK edges: a 5370 bus cycle happens when the clock is raised with LVMA asserted
static void clk_set(bool level)
{
	if (level == bb.clk) return;
	bb.clk = level;
	pins_update();

	if (level) {
		if (pin_level[S_LVMA]) return;				// VMA not asserted: no cycle
		bb.cycle = true;
		bb.cycle_addr = bus_addr();
		bb.cycle_read = !pin_level[S_LRW];			// LRW low = read
		if (bb.cycle_read) {
			bool xcvr_on = !pin_level[S_OE], dir_read = pin_level[S_DIR];
			if (!xcvr_on || !dir_read) problem("read cycle at 0x%02x with transceiver %s", bb.cycle_addr,
				!xcvr_on ? "disabled" : "set to write");
			bb.b_data = hp_bus_read(bb.cycle_addr);
			bb.b_driving = true;
			bb.irq = hp_irq();		// reads can acknowledge interrupts
			bb.nmi = hp_nmi();
			bb.reads++;
			if (bb.trace) elog("bus read  %02x -> %02x", bb.cycle_addr, bb.b_data);
			pins_update();
		}
	} else if (bb.cycle) {
		bb.cycle = false;
		if (bb.cycle_read) {
			bb.b_driving = false;
			pins_update();
		} else {
			bool xcvr_on = !pin_level[S_OE], dir_read = pin_level[S_DIR];
			int i, undriven = 0;
			for (i = 0; i < 8; i++) {
				bool driven;
				gpio_pin_drive(sig_pin[S_LD0 + i], &driven);
				if (!driven) undriven++;
			}
			if (!xcvr_on || dir_read) problem("write cycle at 0x%02x with transceiver %s", bb.cycle_addr,
				!xcvr_on ? "disabled" : "set to read");
			if (undriven) problem("write cycle at 0x%02x with %d data line(s) not driven", bb.cycle_addr, undriven);
			if (bus_addr() != bb.cycle_addr) problem("address changed during write cycle");
			uint8_t d = bus_wdata();
			hp_bus_write(bb.cycle_addr, d);
			bb.writes++;
			if (hp_irq() != bb.irq || hp_nmi() != bb.nmi) { bb.irq = hp_irq(); bb.nmi = hp_nmi(); pins_update(); }
			if (bb.trace) elog("bus write %02x <- %02x", bb.cycle_addr, d);
		}
	}
}

// ---------------------------------------------------------------------------------------------
// peripheral register models (shared by the PRU and the app's own mmap'd accesses)

static bool module_on(uint32_t clkctrl_off) { return (REG(RG_PRCM, clkctrl_off) & 3) == 2; }

static void timer4_written(uint32_t off, uint32_t v)
{
	if (!module_on(CM_PER_TIMER4)) {
		problem("timer4 register write with module clock disabled (CM_PER_TIMER4_CLKCTRL=0x%x): bus fault on hardware",
			REG(RG_PRCM, CM_PER_TIMER4));
		return;
	}
	REG(RG_TIMER4, off) = v;
	if (off == T_TCLR) {
		bb.last_tclr_seen = v;
		if (v & TCLR_ST) {
			if ((REG(RG_PRCM, CLKSEL_TIMER4) & 3) != 1)
				problem("timer4 running from clock source %d, not CLK_M_OSC: 5370 bus clock frequency wrong",
					REG(RG_PRCM, CLKSEL_TIMER4) & 3);
			clk_set(false);			// free running; no bus cycles are decoded while it toggles
		} else {
			clk_set(!!(v & TCLR_SCPWM));
		}
	}
}

static void gpio_written(int bank, uint32_t off, uint32_t v)
{
	volatile uint32_t *g = rg[RG_GPIO0 + bank].mem;
	if (!module_on(gpio_clkctrl[bank])) {
		problem("gpio%d register write with module clock disabled: bus fault on hardware", bank);
		return;
	}
	switch (off) {
	case G_SET: g[G_OUT >> 2] |= v; break;
	case G_CLR: g[G_OUT >> 2] &= ~v; break;
	case G_OE:  g[G_OE >> 2] = v; break;
	case G_OUT: g[G_OUT >> 2] = v; break;
	case G_IN:  break;		// read only
	default:    g[off >> 2] = v; break;
	}
	pins_update();
}

// global (L3/L4) address space as seen by the PRU's OCP master port
static int global_region(uint32_t addr)
{
	int i;
	for (i = 0; i < N_RG; i++)
		if (addr >= rg[i].phys && addr < rg[i].phys + rg[i].size) return i;
	return -1;
}

static bool ocp_master_ok(void)
{
	if (REG(RG_PRUSS, PRUSS_CFG + 4) & (1 << 4)) {
		problem("PRU accessed L3/L4 with SYSCFG.STANDBY_INIT set (OCP master port disabled): stalls on hardware");
		return false;
	}
	return true;
}

static uint32_t pru_read32(void *ctx, uint32_t addr)
{
	(void) ctx;
	if (addr < 0x80000) return REG(RG_PRUSS, addr & ~3u);
	if (!ocp_master_ok()) return 0;
	int r = global_region(addr);
	if (r < 0) { problem("PRU read of unmodelled address 0x%08x", addr); return 0; }
	uint32_t off = addr - rg[r].phys;
	if (r >= RG_GPIO0 && r <= RG_GPIO3) {
		if (!module_on(gpio_clkctrl[r - RG_GPIO0])) problem("gpio%d read with module clock disabled", r - RG_GPIO0);
		if (off == G_IN) pins_update();
	}
	return REG(r, off & ~3u);
}

static void pru_write32(void *ctx, uint32_t addr, uint32_t v)
{
	(void) ctx;
	if (addr < 0x80000) { REG(RG_PRUSS, addr & ~3u) = v; return; }
	if (!ocp_master_ok()) return;
	int r = global_region(addr);
	if (r < 0) { problem("PRU write of unmodelled address 0x%08x", addr); return; }
	uint32_t off = addr - rg[r].phys;
	if (r >= RG_GPIO0 && r <= RG_GPIO3) gpio_written(r - RG_GPIO0, off, v);
	else if (r == RG_TIMER4) timer4_written(off, v);
	else { problem("PRU write to %s+0x%x", rg[r].name, off); REG(r, off) = v; }
}

static uint8_t pru_read8(void *ctx, uint32_t addr)
{
	if (addr < 0x80000) return ((volatile uint8_t *) rg[RG_PRUSS].mem)[addr];
	return (pru_read32(ctx, addr & ~3u) >> (8 * (addr & 3))) & 0xff;
}

static void pru_write8(void *ctx, uint32_t addr, uint8_t v)
{
	if (addr < 0x80000) { ((volatile uint8_t *) rg[RG_PRUSS].mem)[addr] = v; return; }
	problem("PRU byte write to peripheral 0x%08x", addr);
}

// The app's own (ARM-side) writes land directly in the shared register pages. Writes to
// SET/CLR "mailbox" registers and to timer4 are applied here.
static void poll_arm_writes(void)
{
	int b;
	for (b = 0; b < 4; b++) {
		volatile uint32_t *g = rg[RG_GPIO0 + b].mem;
		uint32_t s = __atomic_exchange_n(&g[G_SET >> 2], 0, __ATOMIC_SEQ_CST);
		uint32_t c = __atomic_exchange_n(&g[G_CLR >> 2], 0, __ATOMIC_SEQ_CST);
		if (s || c) {
			if (!module_on(gpio_clkctrl[b])) problem("app wrote gpio%d with module clock disabled", b);
			g[G_OUT >> 2] = (g[G_OUT >> 2] | s) & ~c;
		}
	}
	uint32_t tclr = REG(RG_TIMER4, T_TCLR);
	if (tclr != bb.last_tclr_seen) {
		bb.last_tclr_seen = tclr;
		if (tclr & TCLR_ST) clk_set(false); else clk_set(!!(tclr & TCLR_SCPWM));
	}
	pins_update();
}

// ---------------------------------------------------------------------------------------------
// PRU core

static pru_t pru;
static bool pru_running;
static volatile bool uio_mapped;
static int pru_trace_left;
static volatile bool pru_booted;	// first slice after enable has run (init code done)

static void pru_poll(void)
{
	uint32_t ctrl = REG(RG_PRUSS, PRU0_CTRL);
	bool en = ctrl & 2;

	if (en && !pru_running) {
		if (!module_on(CM_PER_PRUSS)) problem("PRU enabled with PRU-ICSS module clock off");
		pru.iram = (const uint32_t *) &REG(RG_PRUSS, PRU0_IRAM);
		pru.iram_words = 8192 / 4;
		pru.bus = (pru_bus_t) { pru_read32, pru_write32, pru_read8, pru_write8, NULL };
		pru.fast_loops = !getenv("EMU_PRU_SLOW_LOOPS");
		pru_reset(&pru, ctrl >> 16);
		pru_running = true;
		pru_booted = false;
		REG(RG_PRUSS, PRU0_CTRL) = ctrl | (1 << 15);	// RUNSTATE
		elog("PRU0 started at pc 0x%x (first insn 0x%08x)", ctrl >> 16, pru.iram[ctrl >> 16]);
	} else if (!en && pru_running) {
		pru_running = false;
		REG(RG_PRUSS, PRU0_CTRL) = ctrl & ~(1u << 15);
		elog("PRU0 disabled by host after %llu instructions", (unsigned long long) pru.insns);
	}
	if (pru_running && pru_trace_left > 0) {
		char d[96];
		uint32_t pc = pru.pc;
		pru_disasm(pru.iram[pc], pc, d, sizeof d);
		pru_run(&pru, 1);
		elog("pru %04x: %-36s r1=%08x r21=%08x", pc, d, pru.r[1], pru.r[21]);
		pru_trace_left--;
	} else if (pru_running) {
		pru_run(&pru, 4000);
		pru_booted = true;
		if (pru.halted) {
			pru_running = false;
			REG(RG_PRUSS, PRU0_CTRL) &= ~((1u << 15) | 2);
			if (pru.err[0]) problem("%s", pru.err);
			else elog("PRU0 executed HALT");
		}
	}
}

// ---------------------------------------------------------------------------------------------
// display change log + control socket

static char last_dsp[64], last_leds[256];

static void display_changed(void)
{
	// Called on every digit write; log only when the display has settled into something new.
	// (the actual logging happens in the emulator loop)
}

static void log_display_if_changed(void)
{
	char d[64], l[256];
	hp_display_text(d, sizeof d);
	hp_leds_text(l, sizeof l);
	if (strcmp(d, last_dsp) || strcmp(l, last_leds)) {
		strcpy(last_dsp, d);
		strcpy(last_leds, l);
		elog("display \"%s\"  leds [%s]", d, l);
	}
}

static const char *sock_path;

static void ctl_reply(int fd, const char *fmt, ...)
{
	char buf[4096];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (n > (int) sizeof buf) n = sizeof buf;
	if (write(fd, buf, n) < 0) {}
}

static void ctl_command(int fd, char *line)
{
	char cmd[32] = "", a1[128] = "";
	int a2 = 0;
	sscanf(line, "%31s %127s %d", cmd, a1, &a2);

	if (!strcmp(cmd, "display")) {
		char d[64], l[256];
		lock_other();
		hp_display_text(d, sizeof d);
		hp_leds_text(l, sizeof l);
		unlock_other();
		ctl_reply(fd, "%s|%s\n", d, l);
	} else if (!strcmp(cmd, "key")) {
		lock_other();
		int r = hp_key(a1, a2);
		unlock_other();
		if (r) ctl_reply(fd, "ERR unknown key; keys are: %s\n", hp_key_names());
		else { elog("key %s pressed", a1); ctl_reply(fd, "OK\n"); }
	} else if (!strcmp(cmd, "wait")) {
		// wait <regex> [seconds]: until display text matches. The regex is the rest of the line
		// (it may contain spaces); a trailing number is the timeout.
		regex_t re;
		char d[64], rx[256];
		int secs = 10;
		char *p = line + strlen("wait");
		while (*p == ' ') p++;
		snprintf(rx, sizeof rx, "%s", p);
		char *sp = strrchr(rx, ' ');
		if (sp && sp[1] && strspn(sp + 1, "0123456789") == strlen(sp + 1)) { secs = atoi(sp + 1); *sp = 0; }
		uint64_t end = now_us() + (uint64_t) secs * 1000000;
		if (!rx[0] || regcomp(&re, rx, REG_EXTENDED | REG_NOSUB)) { ctl_reply(fd, "ERR bad regex\n"); return; }
		for (;;) {
			lock_other();
			hp_display_text(d, sizeof d);
			unlock_other();
			if (!regexec(&re, d, 0, NULL, 0)) { if (getenv("EMU_DEBUG_WAIT")) ctl_reply(fd, "[rx=\"%s\" d=\"%s\" len %zu] ", rx, d, strlen(d)); ctl_reply(fd, "OK %s\n", d); break; }
			if (now_us() > end) { ctl_reply(fd, "TIMEOUT %s\n", d); break; }
			usleep(20000);
		}
		regfree(&re);
	} else if (!strcmp(cmd, "power")) {
		lock_other();
		hp_power(strcmp(a1, "off") != 0);
		unlock_other();
		elog("5370 power %s", a1);
		ctl_reply(fd, "OK\n");
	} else if (!strcmp(cmd, "trace")) {
		bb.trace = !strcmp(a1, "on");
		ctl_reply(fd, "OK\n");
	} else if (!strcmp(cmd, "stats") || !strcmp(cmd, "problems")) {
		char s[3072];
		unsigned i;
		lock_other();
		hp_stats(s, sizeof s);
		ctl_reply(fd, "bus reads %llu writes %llu  pru insns %llu cycles %llu running %d\n%s",
			(unsigned long long) bb.reads, (unsigned long long) bb.writes,
			(unsigned long long) pru.insns, (unsigned long long) pru.cycles, pru_running, s);
		for (i = 0; i < n_problems; i++) ctl_reply(fd, "PROBLEM x%u: %s\n", problems[i].count, problems[i].msg);
		unlock_other();
		ctl_reply(fd, "END\n");
	} else if (!strcmp(cmd, "quit")) {
		elog("quit requested");
		ctl_reply(fd, "OK\n");
		_exit(0);
	} else {
		ctl_reply(fd, "ERR commands: display | key <name> [ms] | wait <regex> [sec] | power on|off | trace on|off | stats | quit\n");
	}
}

static void *ctl_thread(void *arg)
{
	(void) arg;
	int s = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	strncpy(sa.sun_path, sock_path, sizeof sa.sun_path - 1);
	unlink(sock_path);
	if (s < 0 || bind(s, (struct sockaddr *) &sa, sizeof sa) < 0 || listen(s, 4) < 0) {
		elog("control socket %s: %s", sock_path, strerror(errno));
		return NULL;
	}
	elog("control socket %s", sock_path);
	for (;;) {
		int c = accept(s, NULL, NULL);
		if (c < 0) continue;
		char buf[512];
		int n = 0, r;
		while ((r = read(c, buf + n, sizeof buf - 1 - n)) > 0) {
			n += r;
			buf[n] = 0;
			char *nl;
			while ((nl = strchr(buf, '\n'))) {
				*nl = 0;
				ctl_command(c, buf);
				memmove(buf, nl + 1, n - (nl + 1 - buf) + 1);
				n -= nl + 1 - buf;
			}
		}
		close(c);
	}
	return NULL;
}

// ---------------------------------------------------------------------------------------------
// emulator main loop

static void *emu_thread(void *arg)
{
	(void) arg;
	for (;;) {
		pthread_mutex_lock(&emu_lock);
		poll_arm_writes();
		pru_poll();
		hp_tick(now_us());
		bool irq = hp_irq(), nmi = hp_nmi();
		if (irq != bb.irq || nmi != bb.nmi) { bb.irq = irq; bb.nmi = nmi; pins_update(); }
		log_display_if_changed();
		if (getenv("EMU_WATCH")) {		// debug: log changes to the PRU command words
			static uint32_t prev[8];
			for (int k = 0; k < 8; k++) {
				uint32_t v = REG(RG_PRUSS, k * 4);
				if (v != prev[k]) { elog("watch pruss+0x%02x: %08x -> %08x (pc %04x)", k * 4, prev[k], v, pru.pc); prev[k] = v; }
			}
		}
		bool idle = !pru_running;
		pthread_mutex_unlock(&emu_lock);
		// On hardware the PRU starts within nanoseconds of being enabled, and the app relies on
		// that (PRU init must finish before the app's first command). So once the PRU-ICSS is
		// mapped, spin rather than sleep while waiting for the enable.
		while (lock_waiters) sched_yield();
		if (idle) { if (uio_mapped) sched_yield(); else usleep(200); }
	}
	return NULL;
}

// ---------------------------------------------------------------------------------------------
// interposed libc functions

static int (*real_open)(const char *, int, ...);
static int (*real_openat)(int, const char *, int, ...);
static FILE *(*real_fopen)(const char *, const char *);
static void *(*real_mmap)(void *, size_t, int, int, int, off_t);
static void *(*real_mmap64)(void *, size_t, int, int, int, off64_t);

enum { FD_NONE, FD_DEVMEM, FD_UIO };
static uint8_t fd_kind[1024];
static const char *emu_root;

static int fake_file(const char *content)
{
	int fd = memfd_create("emu", 0);
	if (fd < 0) return -1;
	if (write(fd, content, strlen(content)) < 0) {}
	lseek(fd, 0, SEEK_SET);
	return fd;
}

// map paths the app uses to their emulated equivalents
static const char *map_path(const char *path, char *buf, size_t len)
{
	if (!strncmp(path, "/root/", 6)) { snprintf(buf, len, "%s/%s", emu_root, path + 6); return buf; }
	if (!strcmp(path, "/dev/tty")) return getenv("EMU_TTY") ? getenv("EMU_TTY") : "/dev/null";
	if (strstr(path, "pru_realtime.bin") && path[0] == '/' && getenv("EMU_PRU_BIN")) return getenv("EMU_PRU_BIN");
	return path;
}

static int emu_open(const char *path, int flags, mode_t mode)
{
	char buf[512];

	if (!strcmp(path, "/dev/mem")) {
		int fd = real_open("/dev/null", O_RDONLY);
		if (fd >= 0 && fd < 1024) fd_kind[fd] = FD_DEVMEM;
		elog("open /dev/mem -> emulated (fd %d)", fd);
		return fd;
	}
	if (!strncmp(path, "/dev/uio", 8)) {
		if (getenv("EMU_NO_UIO") || strcmp(path, "/dev/uio0")) { errno = ENOENT; return -1; }
		int fd = real_open("/dev/null", O_RDONLY);
		if (fd >= 0 && fd < 1024) fd_kind[fd] = FD_UIO;
		elog("open %s -> emulated uio_pruss (fd %d)", path, fd);
		return fd;
	}
	if (!strncmp(path, "/sys/class/uio/", 15)) {
		if (getenv("EMU_NO_UIO")) { errno = ENOENT; return -1; }
		if (!strcmp(path, "/sys/class/uio/uio0/maps/map0/addr")) return fake_file("0x4a300000\n");
		if (!strcmp(path, "/sys/class/uio/uio0/maps/map0/size")) return fake_file("0x00080000\n");
		errno = ENOENT;		// like current kernels: no extra maps
		return -1;
	}
	return real_open(map_path(path, buf, sizeof buf), flags, mode);
}

#define OPEN_MODE(flags) ({ mode_t m = 0; if ((flags) & (O_CREAT | __O_TMPFILE)) { va_list ap; va_start(ap, flags); m = va_arg(ap, int); va_end(ap); } m; })

int open(const char *path, int flags, ...) { return emu_open(path, flags, OPEN_MODE(flags)); }
int open64(const char *path, int flags, ...) { return emu_open(path, flags, OPEN_MODE(flags)); }
int __open_2(const char *path, int flags) { return emu_open(path, flags, 0); }
int __open64_2(const char *path, int flags) { return emu_open(path, flags, 0); }
int openat(int dfd, const char *path, int flags, ...)
{
	mode_t m = OPEN_MODE(flags);
	if (path[0] == '/') return emu_open(path, flags, m);
	return real_openat(dfd, path, flags, m);
}
int openat64(int dfd, const char *path, int flags, ...)
{
	mode_t m = OPEN_MODE(flags);
	if (path[0] == '/') return emu_open(path, flags, m);
	return real_openat(dfd, path, flags, m);
}

FILE *fopen(const char *path, const char *mode)
{
	char buf[512];
	return real_fopen(map_path(path, buf, sizeof buf), mode);
}
FILE *fopen64(const char *path, const char *mode) { return fopen(path, mode); }

static void *emu_mmap(void *addr, size_t len, int prot, int flags, int fd, uint64_t off, bool *handled)
{
	*handled = false;
	if (fd < 0 || fd >= 1024 || fd_kind[fd] == FD_NONE) return NULL;
	*handled = true;
	if (fd_kind[fd] == FD_DEVMEM) {
		int i;
		for (i = 0; i < N_RG; i++) {
			if (off >= rg[i].phys && off + len <= rg[i].phys + rg[i].size) {
				elog("mmap /dev/mem 0x%08llx len 0x%zx -> %s", (unsigned long long) off, len, rg[i].name);
				return (void *) ((uint8_t *) rg[i].mem + (off - rg[i].phys));
			}
		}
		problem("mmap of unmodelled physical address 0x%08llx len 0x%zx", (unsigned long long) off, len);
		errno = EINVAL;
		return MAP_FAILED;
	}
	// uio: map0 at offset 0 is the PRU-ICSS; no other maps exist
	if (off == 0 && len <= rg[RG_PRUSS].size) {
		elog("mmap uio map0 len 0x%zx -> pruss", len);
		uio_mapped = true;
		return (void *) rg[RG_PRUSS].mem;
	}
	errno = EINVAL;
	return MAP_FAILED;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
	bool h;
	void *p = emu_mmap(addr, len, prot, flags, fd, (uint64_t) off, &h);
	return h ? p : real_mmap(addr, len, prot, flags, fd, off);
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, off64_t off)
{
	bool h;
	void *p = emu_mmap(addr, len, prot, flags, fd, (uint64_t) off, &h);
	return h ? p : real_mmap64(addr, len, prot, flags, fd, off);
}

// The PRU boots in ~100 ns on hardware, long before the ARM can issue its first command, and
// pru_start() relies on that. The emulator thread can't guarantee it, so whenever the app asks for
// the time (pru_start() does right after enabling the PRU) let a just-enabled PRU finish booting.
static void pru_catch_up(void)
{
	if (!uio_mapped || pru_booted || !(REG(RG_PRUSS, PRU0_CTRL) & 2)) return;
	// taking the lock also waits out a slice the emulator thread may be running right now
	lock_other();
	pru_poll();
	unlock_other();
}

static int (*real_gettimeofday)(void *, void *);
static int (*real_gettimeofday64)(void *, void *);
int gettimeofday(struct timeval *restrict tv, void *restrict tz) { pru_catch_up(); return real_gettimeofday(tv, tz); }
int __gettimeofday64(void *tv, void *tz) { pru_catch_up(); return real_gettimeofday64(tv, tz); }

int mlockall(int flags) { (void) flags; return 0; }

// never let the app halt/reconfigure the machine running the emulator
int system(const char *cmd)
{
	elog("system(\"%s\") suppressed", cmd ? cmd : "(null)");
	return 0;
}

FILE *popen(const char *cmd, const char *type)
{
	elog("popen(\"%s\") suppressed", cmd);
	return real_fopen("/dev/null", type);
}

// ---------------------------------------------------------------------------------------------
// setup

static void load_pinmux(void)
{
	const char *f = getenv("EMU_PINMUX");
	int n = 0;
	// AM335x reset state for the pads we care about: mode 7, pull-down, receiver enabled
	for (int i = 0; i < N_SIG; i++) REG(RG_CTRL, 0x800 + pins[i].pad) = 0x27;
	if (!f) { elog("no EMU_PINMUX: pads in reset state (as if the BB-HP5370 overlay was not loaded)"); return; }
	FILE *fp = real_fopen(f, "r");
	if (!fp) { elog("EMU_PINMUX %s: %s", f, strerror(errno)); return; }
	unsigned off, val;
	char line[128];
	while (fgets(line, sizeof line, fp))
		if (sscanf(line, "%x %x", &off, &val) == 2 && off < 0x238) { REG(RG_CTRL, 0x800 + off) = val; n++; }
	fclose(fp);
	elog("pinmux: %d pads from %s", n, f);
}

__attribute__((constructor))
static void emu_init(void)
{
	int i;
	char *e;

	real_open = dlsym(RTLD_NEXT, "open64");
	if (!real_open) real_open = dlsym(RTLD_NEXT, "open");
	real_openat = dlsym(RTLD_NEXT, "openat64");
	if (!real_openat) real_openat = dlsym(RTLD_NEXT, "openat");
	real_fopen = dlsym(RTLD_NEXT, "fopen64");
	if (!real_fopen) real_fopen = dlsym(RTLD_NEXT, "fopen");
	real_mmap = dlsym(RTLD_NEXT, "mmap");
	real_mmap64 = dlsym(RTLD_NEXT, "mmap64");
	real_gettimeofday = dlsym(RTLD_NEXT, "gettimeofday");
	real_gettimeofday64 = dlsym(RTLD_NEXT, "__gettimeofday64");
	if (!real_gettimeofday64) real_gettimeofday64 = real_gettimeofday;

	setvbuf(stdout, NULL, _IOLBF, 0);		// app output appears in logs as it happens
	logf_ = stderr;
	if ((e = getenv("EMU_LOG"))) { FILE *f = real_fopen(e, "a"); if (f) logf_ = f; }
	t0_us = now_us();
	emu_root = getenv("EMU_ROOT") ? getenv("EMU_ROOT") : "./emu-root";
	mkdir(emu_root, 0755);
	sock_path = getenv("EMU_SOCK") ? getenv("EMU_SOCK") : "./emu.sock";
	bb.trace = getenv("EMU_TRACE") != NULL;
	pru_trace_left = getenv("EMU_PRU_TRACE") ? atoi(getenv("EMU_PRU_TRACE")) : 0;

	for (i = 0; i < N_RG; i++) {
		void *p = real_mmap(NULL, rg[i].size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED) { perror("emu mmap"); _exit(1); }
		rg[i].mem = p;
	}
	for (i = 0; i < N_SIG; i++) sig_pin[pins[i].sig] = i;

	// SoC state as a running BeagleBoard.org kernel leaves it
	REG(RG_PRCM, CM_WKUP_GPIO0) = 2;
	REG(RG_PRCM, CM_PER_GPIO1) = 2;
	REG(RG_PRCM, CM_PER_GPIO2) = 2;
	REG(RG_PRCM, CM_PER_GPIO3) = 2;
	REG(RG_PRCM, CM_PER_PRUSS) = 2;					// uio_pruss enables PRU-ICSS
	REG(RG_PRCM, CM_PER_TIMER4) = 0x30000;			// disabled, idle
	REG(RG_PRCM, CLKSEL_TIMER4) = (e = getenv("EMU_TIMER4_CLKSEL")) ? strtoul(e, NULL, 0) : 1;
	for (i = 0; i < 4; i++) {
		REG(RG_GPIO0 + i, 0) = 0x50600801;			// revision
		REG(RG_GPIO0 + i, G_OE) = 0xffffffff;		// all inputs
	}
	REG(RG_PRUSS, INTC_REV) = 0x4e82a900;			// prussdrv checks this to identify an AM33xx PRU-ICSS
	REG(RG_PRUSS, PRUSS_CFG + 4) = 0x1a;			// SYSCFG: STANDBY_INIT set after reset
	REG(RG_PRUSS, PRU0_CTRL) = 1;					// SOFT_RST_N, disabled
	load_pinmux();

	hp_init();
	hp_display_changed = display_changed;
	pins_update();

	pthread_t t;
	pthread_create(&t, NULL, emu_thread, NULL);
	pthread_create(&t, NULL, ctl_thread, NULL);
	elog("HP 5370 board emulator loaded");
}
