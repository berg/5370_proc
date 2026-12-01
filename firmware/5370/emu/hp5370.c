// Behavioral model of the HP 5370 instrument, as seen on the processor-board bus.
//
// Sources: 5370/5370_regs.h (register map, from the manual & schematics), 5370/5370.h (address
// decode), support/front_panel.[ch] (key scan codes, LED and 7-segment encodings).
// The front panel tables below are copies of facts about the instrument, kept independent of
// the app's code on purpose so the emulator can catch mistakes in it.
//
// Established (manual sections cited in the code, plus the ROM's own IRQ handler at 0x791b):
//  - I1: bit 7 = A16 interrupt (MAN ARM / LOCAL buttons, manual 8-193), cleared by reading I1;
//    bits 1 (MAN ARM) and 2 (LOCAL) are ACTIVE LOW. 5370_regs.h and the manual's wording suggest
//    active high, but the ROM tests them as active low.
//  - Front-panel keys pull LIRQ (A11 schematic, manual fig. 8-27), cleared by reading 0x60. The
//    ROM debounces by reading 0x60 twice and needs exactly one row bit (0-3) plus the column (4-6).
//  - Measurements: arming via O2, end of measurement = LPROC (N0ST bit 6, active low) at stop
//    coincidence; counts N0 + 257*(N1-N2)/256 in 5 ns units (manual 8-82..8-85).
// Still guesses / not done: period and frequency modes (period currently comes out as TI - period),
// N0 overflow for intervals > ~164 us, event counter N3, sample-rate timer, trigger level DACs.
// Set EMU_TI_NS / EMU_PERIOD_NS to give the instrument an input signal; without them it waits
// forever for a start pulse, like a real 5370B with nothing connected (manual 8-87).

#include "hp5370.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <math.h>

void (*hp_display_changed)(void);

// ---- address map (5370.h) ----
#define A_ARM(o)	(0x50 + (o))
#define A_DSP(o)	(0x60 + (o))
#define A_LEDS_LO	0x63			// LED latches are at 0x6f - n, n = 0..12
#define A_LEDS_HI	0x6f
#define A_7SEG(o)	(0x70 + (o))

// read registers
#define R_LDACSR0	A_ARM(0)
#define R_LDACSR	A_ARM(1)
#define R_SWITCHES	A_ARM(2)
#define R_I1		A_ARM(3)
#define R_ST		A_ARM(4)
#define R_N0ST		A_ARM(5)
#define R_N0H		A_ARM(6)
#define R_N0L		A_ARM(7)
#define R_N1N2H		A_ARM(8)
#define R_N1N2L		A_ARM(9)
#define R_N3H		A_ARM(0xa)
#define R_N3L		A_ARM(0xb)
#define R_KEY_SCAN	A_DSP(0)

// write registers
#define W_SPARE		A_ARM(0)
#define W_LDACCW	A_ARM(1)
#define W_DACSTART	A_ARM(2)
#define W_DACSTOP	A_ARM(3)
#define W_O2		A_ARM(4)
#define W_O1		A_ARM(5)
#define W_O3		A_ARM(6)

#define DSR_VOK		0x01
#define DCW_SPARE	0x08
#define DSR_SPARE	0x02
#define I1_IRQ		0x80
#define I1_RTI_MASK	0x40
#define I1_RST_TEST	0x20
#define I1_LRMT		0x08
#define I1_LRTL		0x04		// LOCAL button (A16 interrupt reason), active low
#define I1_MAN_ARM	0x02		// MAN ARM button (A16 interrupt reason), active low
#define O1_LRM_MASK	0x80
#define O1_RTI_MASK	0x40
#define O3_RST_TEST	0x40		// active low

// ---- front panel ----
#define LDS(n)	((7 - (n)) << 4)
#define D0 0x01
#define D1 0x02
#define D2 0x04
#define D3 0x08
#define D4 0x80

typedef struct { const char *name; uint8_t code; } key_t_;
static const key_t_ keys[] = {
	{ "lcl_rmt", D4 },      { "man_arm", 0xfe },	// both handled via A16, see hp_key()
	{ "ti", LDS(0)|D0 },    { "trg_lvl", LDS(1)|D0 }, { "mean", LDS(2)|D0 },    { "std_dev", LDS(3)|D0 },
	{ "1", LDS(4)|D0 },    { "100", LDS(5)|D0 },     { "ti_only", LDS(6)|D0 }, { "+-ti", LDS(7)|D0 },
	{ "reset", LDS(6)|D3 }, { "freq", LDS(0)|D1 },    { "period", LDS(1)|D1 },  { "min", LDS(2)|D1 },
	{ "max", LDS(3)|D1 },   { "1k", LDS(4)|D1 },      { "10k", LDS(5)|D1 },     { "ext_hoff", LDS(6)|D1 },
	{ "per_compl", LDS(7)|D1 },
	{ "1_per", LDS(0)|D2 }, { ".01s", LDS(1)|D2 },    { "dsp_ref", LDS(2)|D2 }, { "clr_ref", LDS(3)|D2 },
	{ "100k", LDS(4)|D2 },  { "ext_arm", LDS(7)|D2 },
	{ ".1s", LDS(0)|D3 },   { "1s", LDS(1)|D3 },      { "dsp_evts", LDS(2)|D3 }, { "set_ref", LDS(3)|D3 },
	{ "man_rate", LDS(4)|D3 },
	{ "man_input", 0x00 },
};
#define N_KEYS (sizeof keys / sizeof keys[0])

// LED latch n (bus address 0x6f - n) and bit -> name. From front_panel.[ch]:
// latch DSF=0, DSE=1, DSD=2, DSC=3, DSB=4, DSA=5, DS9=6, DS8=7, DS7=8, DS6=9, DS5=0xa, DS4=0xb, DS3=0xc
// bit L0=1, L1=2, L2=4, L3=8
typedef struct { uint8_t latch, bit; const char *name; } led_t;
static const led_t leds[] = {
	// key LEDs
	{ 5, 8, "rmt" },     { 0, 1, "ti" },       { 1, 1, "trg_lvl" },  { 2, 1, "mean" },     { 3, 1, "std_dev" },
	{ 4, 1, "1" },       { 5, 1, "100" },      { 6, 1, "ti_only" },  { 7, 1, "+-ti" },
	{ 6, 8, "reset" },   { 0, 2, "freq" },     { 1, 2, "period" },   { 2, 2, "min" },      { 3, 2, "max" },
	{ 4, 2, "1k" },      { 5, 2, "10k" },      { 6, 2, "ext_hoff" },
	{ 0, 4, "1_per" },   { 1, 4, ".01s" },     { 2, 4, "dsp_ref" },  { 4, 4, "100k" },     { 7, 4, "ext_arm" },
	{ 0, 8, ".1s" },     { 1, 8, "1s" },       { 2, 8, "dsp_evts" }, { 3, 8, "set_ref" },  { 4, 8, "man_rate" },
	{ 7, 8, "man_input" },
	// units annunciators
	{ 8, 1, "*" },  { 9, 1, "k" }, { 0xa, 1, "evt" }, { 0xb, 4, "lstn" },
	{ 8, 2, "M" },  { 9, 2, "m" }, { 0xa, 2, "Hz" },  { 0xc, 4, "talk" },
	{ 8, 4, "u" },  { 9, 4, "n" }, { 0xa, 4, "s" },   { 0xc, 1, "boost1" },
	{ 8, 8, "of" }, { 9, 8, "p" }, { 0xa, 8, "V" },   { 0xc, 2, "boost2" },
};

// 7-segment font: T=01 TR=02 BR=04 B=08 BL=10 TL=20 M=40 DP=80
typedef struct { char c; uint8_t segs; } seg_t;
static const seg_t font[] = {
	{'0',0x3f},{'1',0x06},{'2',0x5b},{'3',0x4f},{'4',0x66},{'5',0x6d},{'6',0x7d},{'7',0x07},{'8',0x7f},{'9',0x6f},
	{'A',0x77},{'b',0x7c},{'c',0x58},{'d',0x5e},{'E',0x79},{'F',0x71},{'g',0x6f},{'h',0x74},{'i',0x04},{'J',0x0c},
	{'L',0x38},{'n',0x54},{'o',0x5c},{'P',0x73},{'r',0x50},{'S',0x6d},{'t',0x78},{'u',0x1c},{'U',0x3e},{'y',0x6e},
	{'k',0x75},{'m',0x2b},{'q',0x67},{'v',0x2a},{'w',0x6a},{'x',0x49},{'Y',0x72},
	{'-',0x40},{'_',0x08},{'=',0x48},{' ',0x00},{'?',0x53},
};

// ---- state ----
static struct {
	bool power, in_reset;
	uint8_t digits[16];
	uint8_t latches[16];
	uint8_t o1, o2, o3, ldaccw, dac_start, dac_stop;
	uint8_t switches;
	// keys
	int key_idx;			// -1 = none
	uint64_t key_until_us;
	bool key_irq;
	uint64_t now;
	// A16 interrupt (manual 8-193): set by the MAN ARM and LOCAL buttons, cleared by reading I1
	// measurement (manual 8-80..8-88): armed by O2, completes (LPROC low) at stop coincidence
	double ti_ns;			// simulated time interval between START and STOP inputs; 0 = no input
	double period_ns;		// simulated period of the input signal
	double meas_t;			// interval the current measurement will report
	bool armed, eom;
	uint64_t meas_due;
	int32_t n0;				// N0: 5 ns reference counts (sign + 16-bit magnitude on the bus)
	int32_t n1n2;			// 257 * (N1 - N2), 18-bit two's complement on the bus
	uint32_t meas_count;
	bool a16_irq;
	uint8_t a16_why;		// I1_MAN_ARM or I1_LRTL
	// stats
	uint32_t reads[128], writes[128];
	uint32_t unknown_reads, unknown_writes;
} hp;

void hp_init(void)
{
	char *e;
	memset(&hp, 0, sizeof hp);
	hp.power = true;
	hp.key_idx = -1;
	hp.switches = (e = getenv("EMU_SWITCHES")) ? strtoul(e, NULL, 0) : 0xff;
	hp.ti_ns = (e = getenv("EMU_TI_NS")) ? atof(e) : 0;
	hp.period_ns = (e = getenv("EMU_PERIOD_NS")) ? atof(e) : 0;
}

void hp_set_reset(bool asserted)
{
	if (asserted && !hp.in_reset) {
		hp.o1 = hp.o2 = hp.o3 = 0;
		hp.a16_irq = false;
	}
	hp.in_reset = asserted;
}

void hp_power(bool on) { hp.power = on; }

static uint8_t key_code(void)
{
	if (hp.key_idx < 0) return 0xff;		// KEY_IDLE
	return keys[hp.key_idx].code;
}

uint8_t hp_bus_read(uint8_t addr)
{
	uint8_t d;
	hp.reads[addr & 0x7f]++;

	switch (addr) {
	case R_LDACSR0:
	case R_LDACSR:
		d = (hp.power ? DSR_VOK : 0) | ((hp.ldaccw & DCW_SPARE) ? DSR_SPARE : 0);
		break;
	case R_SWITCHES:
		d = hp.switches;
		break;
	case R_I1:
		// I1_IRQ flags the arming/real-time interrupt only. A key press pulls the IRQ line without
		// setting it; the ROM's handler then goes on to read the key scan register.
		// From the ROM's IRQ handler (0x7922): MAN ARM (0x02) and LOCAL (0x04) are ACTIVE LOW;
		// I1_IRQ (0x80) set with neither button low means "nothing to do" (RTI); I1_IRQ clear
		// means the interrupt came from the keyboard, which the handler then reads at 0x60.
		d = (hp.a16_irq ? I1_IRQ : 0) |
			((hp.a16_irq && hp.a16_why == I1_MAN_ARM) ? 0 : I1_MAN_ARM) |
			((hp.a16_irq && hp.a16_why == I1_LRTL) ? 0 : I1_LRTL) |
			(hp.o1 & O1_RTI_MASK ? I1_RTI_MASK : 0) |
			((hp.o3 & O3_RST_TEST) ? 0 : I1_RST_TEST) |
			(hp.o1 & O1_LRM_MASK ? I1_LRMT : 0);
		hp.a16_irq = false;		// "addressing U14(9) ... resets the Interrupt Request" (8-193)
		break;
	case R_ST:
		d = 0x80;					// oven ok, internal time base
		break;
	case R_N0ST:
		d = (hp.eom ? 0 : 0x40) |					// EOM [lproc], active low
			(hp.n0 >= 0 ? 0x20 : 0) |				// N0 sign: 1 = positive
			(hp.armed && !hp.eom ? 0x10 : 0) |		// armed flag
			((hp.n1n2 >> 16) & 3);					// N1N2 bits 17,16
		break;
	case R_N0H:   d = (abs(hp.n0) >> 8) & 0xff; break;
	case R_N0L:   d = abs(hp.n0) & 0xff; break;
	case R_N1N2H: d = (hp.n1n2 >> 8) & 0xff; break;
	case R_N1N2L: d = hp.n1n2 & 0xff; break;
	case R_N3H: case R_N3L:
		d = 0;
		break;
	case R_KEY_SCAN:
		d = key_code();
		hp.key_irq = false;			// reading the scan code acknowledges the key interrupt
		break;
	default:
		// HP-IB board (0x00..0x0f) and anything else: not installed, bus floats
		hp.unknown_reads++;
		d = 0x00;
		break;
	}
	return d;
}

void hp_bus_write(uint8_t addr, uint8_t data)
{
	hp.writes[addr & 0x7f]++;

	if (addr >= A_7SEG(0)) {
		if (hp.digits[addr - A_7SEG(0)] != data) {
			hp.digits[addr - A_7SEG(0)] = data;
			if (hp_display_changed) hp_display_changed();
		}
		return;
	}
	if (addr >= A_LEDS_LO && addr <= A_LEDS_HI) {
		int n = A_LEDS_HI - addr;
		if (hp.latches[n] != data) {
			hp.latches[n] = data;
			if (hp_display_changed) hp_display_changed();
		}
		return;
	}
	switch (addr) {
	case W_SPARE: break;
	case W_LDACCW: hp.ldaccw = data; break;
	case W_DACSTART: hp.dac_start = data; break;
	case W_DACSTOP: hp.dac_stop = data; break;
	case W_O2:
	{
		bool was = hp.o2 & 0x03;
		hp.o2 = data;
		// arming: O2_MAN_ARM (0x02) or O2_ARM_EN (0x01) going active (both active high).
		// TI modes pulse MAN_ARM; period mode (seen from the ROM: O2 = 0x31) sets ARM_EN with HTOGL.
		if ((data & 0x03) && (!was || (data & 0x02))) {
			double t = (data & 0x20) ? hp.period_ns : hp.ti_ns;	// O2_HTOGL: start/stop on successive edges
			hp.armed = true;
			hp.eom = false;
			hp.meas_t = t;
			if (t > 0) hp.meas_due = hp.now + 1 + (uint64_t) (t / 1000);
		}
		break;
	}
	case W_O1:
		hp.o1 = data;
		break;
	case W_O3:
		hp.o3 = data;
		if (!(data & 0x01)) { hp.n0 = hp.n1n2 = 0; hp.eom = false; }	// O3_N012_RST (active low)
		if (!(data & 0x20)) hp.armed = false;							// O3_LARMRST (active low)
		break;
	default: hp.unknown_writes++; break;
	}
}

bool hp_irq(void)
{
	return hp.a16_irq || hp.key_irq;
}

bool hp_nmi(void) { return false; }

// Counts for a time interval t (manual 8-82..8-85). The interpolators run at 5 ns * 257/256, so
//   t / 5 ns = N0 + 257 * (N1 - N2) / 256
// which can represent any multiple of 5/256 ns (~20 ps): with k = round(t / (5/256 ns)),
// N1 - N2 = d where 257 d == k (mod 256), i.e. d == k (mod 256), and N0 = (k - 257 d) / 256.
static void make_counts(double t_ns)
{
	int64_t k = llround(t_ns / 5.0 * 256.0);
	int32_t d = (int32_t) (((k % 256) + 256) % 256);
	if (d > 127) d -= 256;					// keep N1 - N2 within the 9-bit signed range
	hp.n0 = (int32_t) ((k - 257 * (int64_t) d) / 256);
	hp.n1n2 = 257 * d;
}

void hp_tick(uint64_t now_us)
{
	hp.now = now_us;
	if (hp.armed && !hp.eom && hp.meas_t > 0 && hp.meas_due && now_us >= hp.meas_due) {
		make_counts(hp.meas_t);
		hp.eom = true;
		hp.meas_due = 0;
		hp.meas_count++;
	}
	if (hp.key_idx >= 0 && now_us >= hp.key_until_us) hp.key_idx = -1;
}

int hp_key(const char *name, int hold_ms)
{
	unsigned i;
	for (i = 0; i < N_KEYS; i++) {
		if (!strcasecmp(name, keys[i].name)) {
			if (!strcmp(keys[i].name, "man_arm") || !strcmp(keys[i].name, "lcl_rmt")) {
				// these two buttons interrupt via A16 and are reported in I1 (manual 8-193)
				hp.a16_irq = true;
				hp.a16_why = !strcmp(keys[i].name, "man_arm") ? I1_MAN_ARM : I1_LRTL;
				return 0;
			}
			hp.key_idx = i;
			hp.key_until_us = hp.now + (uint64_t) (hold_ms > 0 ? hold_ms : 200) * 1000;
			hp.key_irq = true;
			return 0;
		}
	}
	return -1;
}

const char *hp_key_names(void)
{
	static char buf[512];
	unsigned i;
	buf[0] = 0;
	for (i = 0; i < N_KEYS; i++) { strcat(buf, keys[i].name); strcat(buf, " "); }
	return buf;
}

void hp_display_text(char *buf, int len)
{
	int i, n = 0;
	unsigned j;
	for (i = 0; i < 16 && n < len - 3; i++) {
		uint8_t s = hp.digits[i], seg = s & 0x7f;
		char c = '#';	// unknown pattern
		for (j = 0; j < sizeof font / sizeof font[0]; j++)
			if (font[j].segs == seg) { c = font[j].c; break; }
		if (s & 0x80) buf[n++] = '.';		// the decimal point is to the left of its digit
		buf[n++] = c;
	}
	buf[n] = 0;
}

void hp_leds_text(char *buf, int len)
{
	int n = 0, l, b;
	unsigned i;
	buf[0] = 0;
	for (l = 0; l < 16; l++) {
		for (b = 0; b < 4; b++) {
			if (!(hp.latches[l] & (1 << b))) continue;
			const char *name = NULL;
			for (i = 0; i < sizeof leds / sizeof leds[0]; i++)
				if (leds[i].name && leds[i].latch == l && leds[i].bit == (1 << b)) { name = leds[i].name; break; }
			if (name) n += snprintf(buf + n, len - n, "%s ", name);
			else n += snprintf(buf + n, len - n, "L%x.%d ", l, b);
			if (n >= len) return;
		}
	}
}

void hp_stats(char *buf, int len)
{
	int n = 0, a;
	n += snprintf(buf + n, len - n, "o1=%02x o2=%02x o3=%02x ldaccw=%02x  measurements %u (ti %.3f ns)\n",
		hp.o1, hp.o2, hp.o3, hp.ldaccw, hp.meas_count, hp.ti_ns);
	n += snprintf(buf + n, len - n, "reads:");
	for (a = 0; a < 128 && n < len; a++) if (hp.reads[a]) n += snprintf(buf + n, len - n, " %02x:%u", a, hp.reads[a]);
	n += snprintf(buf + n, len - n, "\nwrites:");
	for (a = 0; a < 128 && n < len; a++) if (hp.writes[a]) n += snprintf(buf + n, len - n, " %02x:%u", a, hp.writes[a]);
	if (n < len) snprintf(buf + n, len - n, "\n");
}
