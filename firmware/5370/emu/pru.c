// PRU instruction-set emulator. See pru.h.
// Encodings are taken from pru/pasm/pasmop.c (the assembler used to build pru_realtime.bin).

#include "pru.h"
#include <stdio.h>
#include <string.h>

static const uint32_t fmask[8]  = { 0xff, 0xff, 0xff, 0xff, 0xffff, 0xffff, 0xffff, 0xffffffff };
static const int      fshift[8] = { 0, 8, 16, 24, 0, 8, 16, 0 };
static const int      fwidth[8] = { 8, 8, 8, 8, 16, 16, 16, 32 };
static const char    *fname[8]  = { ".b0", ".b1", ".b2", ".b3", ".w0", ".w1", ".w2", "" };

// AM335x PRU0 constant table (TRM 4.4.1.1); entries 24-31 assume CTBIR/CTPPR = 0
static const uint32_t ctab[32] = {
	0x00020000, 0x48040000, 0x4802a000, 0x00030000, 0x00026000, 0x48060000, 0x48030000, 0x00028000,
	0x46000000, 0x4a100000, 0x48318000, 0x48022000, 0x48024000, 0x48310000, 0x481cc000, 0x481d0000,
	0x481a0000, 0x4819c000, 0x48300000, 0x48302000, 0x48304000, 0x00032400, 0x480c8000, 0x480ca000,
	0x00000000, 0x00002000, 0x0002e000, 0x00032000, 0x00000000, 0x49000000, 0x40000000, 0x80000000,
};

static inline uint32_t rd(pru_t *p, int reg, int f)
{
	return (p->r[reg] >> fshift[f]) & fmask[f];
}

static inline void wr(pru_t *p, int reg, int f, uint32_t v)
{
	p->r[reg] = (p->r[reg] & ~(fmask[f] << fshift[f])) | ((v & fmask[f]) << fshift[f]);
}

static inline uint32_t op2_val(pru_t *p, uint32_t w)
{
	if (w & (1u << 24)) return (w >> 16) & 0xff;
	return rd(p, (w >> 16) & 0x1f, (w >> 21) & 7);
}

void pru_reset(pru_t *p, uint32_t pc)
{
	memset(p->r, 0, sizeof(p->r));
	p->pc = pc;
	p->carry = false;
	p->halted = false;
	p->err[0] = 0;
}

static void illegal(pru_t *p, uint32_t w, const char *why)
{
	snprintf(p->err, sizeof(p->err), "PRU: %s at pc 0x%04x (insn 0x%08x)", why, p->pc, w);
	p->halted = true;
}

static uint32_t burst_len(pru_t *p, uint32_t w)
{
	uint32_t utmp = ((w >> 21) & 0x70) | ((w >> 12) & 0x0e) | ((w >> 7) & 1);
	if (utmp < 124) return utmp + 1;
	return (p->r[0] >> (8 * (utmp - 124))) & 0xff;	// length taken from R0.bn
}

static void burst(pru_t *p, uint32_t w, bool load, uint32_t addr)
{
	uint32_t len = burst_len(p, w);
	uint32_t bi = (w & 0x1f) * 4 + ((w >> 5) & 3);	// starting byte in register file
	uint32_t i;

	if (bi + len > 32 * 4) { illegal(p, w, "burst past r31"); return; }

	if ((addr & 3) == 0 && (bi & 3) == 0 && (len & 3) == 0) {
		for (i = 0; i < len; i += 4) {
			uint32_t *r = &p->r[(bi + i) / 4];
			if (load) *r = p->bus.read32(p->bus.ctx, addr + i);
			else p->bus.write32(p->bus.ctx, addr + i, *r);
		}
	} else {
		for (i = 0; i < len; i++) {
			uint32_t reg = (bi + i) / 4, sh = 8 * ((bi + i) % 4);
			if (load) {
				uint8_t b = p->bus.read8(p->bus.ctx, addr + i);
				p->r[reg] = (p->r[reg] & ~(0xffu << sh)) | ((uint32_t) b << sh);
			} else {
				p->bus.write8(p->bus.ctx, addr + i, (p->r[reg] >> sh) & 0xff);
			}
		}
	}
	// local memory ~1 cycle/word, the L3/L4 global bus is much slower
	p->cycles += (addr < 0x80000) ? (len + 3) / 4 : 40;
}

static void alu(pru_t *p, uint32_t w)
{
	int aop = (w >> 25) & 0xf;
	int dst = w & 0x1f, df = (w >> 5) & 7;
	uint32_t a = rd(p, (w >> 8) & 0x1f, (w >> 13) & 7);
	uint32_t b = op2_val(p, w);
	uint64_t r = 0;
	int width = fwidth[df];

	switch (aop) {
	case 0:  r = (uint64_t) a + b;                p->carry = (r >> width) & 1; break;	// ADD
	case 1:  r = (uint64_t) a + b + p->carry;     p->carry = (r >> width) & 1; break;	// ADC
	case 2:  r = (uint64_t) a - b;                p->carry = (r >> width) & 1; break;	// SUB
	case 3:  r = (uint64_t) a - b - p->carry;     p->carry = (r >> width) & 1; break;	// SUC
	case 4:  r = (uint64_t) a << (b & 0x1f); break;										// LSL
	case 5:  r = a >> (b & 0x1f); break;													// LSR
	case 6:  r = (uint64_t) b - a;                p->carry = (r >> width) & 1; break;	// RSB
	case 7:  r = (uint64_t) b - a - p->carry;     p->carry = (r >> width) & 1; break;	// RSC
	case 8:  r = a & b; break;																// AND
	case 9:  r = a | b; break;																// OR
	case 10: r = a ^ b; break;																// XOR
	case 11: r = ~a; break;																	// NOT
	case 12: r = a < b ? a : b; break;														// MIN
	case 13: r = a > b ? a : b; break;														// MAX
	case 14: r = a & ~(1u << (b & 0x1f)); break;											// CLR
	case 15: r = a | (1u << (b & 0x1f)); break;											// SET
	}
	wr(p, dst, df, (uint32_t) r);
	p->pc++;
}

static uint32_t jump_target(pru_t *p, uint32_t w)
{
	if (w & (1u << 24)) return (w >> 8) & 0xffff;
	return rd(p, (w >> 16) & 0x1f, (w >> 21) & 7);
}

// "sub rX, rX, 1" at pc-1 followed by "qbne <pc-1>, rX, 0": a delay loop
static bool is_delay_loop(pru_t *p, uint32_t w, int32_t off)
{
	if (off != -1 || p->pc == 0 || ((w >> 27) & 0x1f) != 0xd) return false;
	if (!(w & (1u << 24)) || ((w >> 16) & 0xff) != 0) return false;			// compare with #0
	uint32_t prev = p->iram[p->pc - 1];
	int reg = (w >> 8) & 0x1f;
	if (((w >> 13) & 7) != 7) return false;
	return (prev >> 25) == 2 && (prev & (1u << 24)) && ((prev >> 16) & 0xff) == 1 &&
		(prev & 0x1f) == (uint32_t) reg && ((prev >> 5) & 7) == 7 &&
		((prev >> 8) & 0x1f) == (uint32_t) reg && ((prev >> 13) & 7) == 7;
}

int pru_run(pru_t *p, int n)
{
	int i;

	for (i = 0; i < n && !p->halted; i++) {
		if (p->pc >= p->iram_words) { illegal(p, 0, "pc outside IRAM"); break; }
		uint32_t w = p->iram[p->pc];
		uint32_t top3 = w >> 29;
		p->insns++;
		p->cycles++;

		switch (top3) {
		case 0:
			alu(p, w);
			break;

		case 1: {
			int sub = (w >> 25) & 0xf;
			int dst = w & 0x1f, df = (w >> 5) & 7;
			switch (sub) {
			case 0:		// JMP
				p->pc = jump_target(p, w);
				break;
			case 1: {	// JAL
				uint32_t t = jump_target(p, w);
				wr(p, dst, df, p->pc + 1);
				p->pc = t;
				break;
			}
			case 2:		// LDI
				if (w & (1u << 24)) { illegal(p, w, "bad LDI"); break; }
				wr(p, dst, df, (w >> 8) & 0xffff);
				p->pc++;
				break;
			case 3: {	// LMBD
				uint32_t a = rd(p, (w >> 8) & 0x1f, (w >> 13) & 7);
				uint32_t bit = op2_val(p, w) & 1;
				int width = fwidth[(w >> 13) & 7], k;
				uint32_t res = 32;
				for (k = width - 1; k >= 0; k--)
					if (((a >> k) & 1) == bit) { res = k; break; }
				wr(p, dst, df, res);
				p->pc++;
				break;
			}
			case 5:		// HALT
				p->halted = true;
				break;
			case 15:	// SLP: nothing to wake us, treat as no-op
				p->pc++;
				break;
			default:
				illegal(p, w, "unimplemented format-2 instruction");
				break;
			}
			break;
		}

		case 2: case 3: {	// quick branches
			int cond = (w >> 27) & 7;
			int32_t off = (w & 0xff) | (((w >> 25) & 3) << 8);
			if (off & 0x200) off -= 0x400;
			bool take;
			if (cond == 7) take = true;		// QBA
			else {
				uint32_t a = rd(p, (w >> 8) & 0x1f, (w >> 13) & 7);
				uint32_t b = op2_val(p, w);
				// note PRU semantics: QBGT label, Rn, OP  branches if OP > Rn
				switch (cond) {
				case 1: take = b <  a; break;	// QBLT
				case 2: take = b == a; break;	// QBEQ
				case 3: take = b <= a; break;	// QBLE
				case 4: take = b >  a; break;	// QBGT
				case 5: take = b != a; break;	// QBNE
				case 6: take = b >= a; break;	// QBGE
				default: take = false; illegal(p, w, "bad quick branch"); break;
				}
			}
			if (take && p->fast_loops && is_delay_loop(p, w, off)) {
				int reg = (w >> 8) & 0x1f;
				p->cycles += 2 * (uint64_t) p->r[reg];
				p->r[reg] = 0;
				take = false;
			}
			p->pc = take ? p->pc + off : p->pc + 1;
			break;
		}

		case 6: {	// QBBC / QBBS
			int kind = (w >> 27) & 3;
			int32_t off = (w & 0xff) | (((w >> 25) & 3) << 8);
			if (off & 0x200) off -= 0x400;
			uint32_t a = rd(p, (w >> 8) & 0x1f, (w >> 13) & 7);
			uint32_t bit = (a >> (op2_val(p, w) & 0x1f)) & 1;
			bool take;
			if (kind == 1) take = !bit;			// QBBC
			else if (kind == 2) take = bit;		// QBBS
			else { take = false; illegal(p, w, "bad bit-test branch"); }
			p->pc = take ? p->pc + off : p->pc + 1;
			break;
		}

		case 4: case 7: {	// SBCO/LBCO, SBBO/LBBO
			uint32_t top4 = w >> 28;
			uint32_t idx = (w >> 8) & 0x1f;
			uint32_t base = (top4 >= 0xe) ? p->r[idx] : ctab[idx];
			uint32_t off = op2_val(p, w);
			bool load = top4 & 1;
			burst(p, w, load, base + off);
			p->pc++;
			break;
		}

		default:
			illegal(p, w, "unimplemented instruction");
			break;
		}
	}
	return i;
}

// ---- disassembler (for checking the decoder against the pasm listing) ----

static void reg_s(char *b, int len, int reg, int f) { snprintf(b, len, "r%d%s", reg, fname[f]); }

static void op2_s(uint32_t w, char *b, int len)
{
	if (w & (1u << 24)) snprintf(b, len, "%d", (w >> 16) & 0xff);
	else reg_s(b, len, (w >> 16) & 0x1f, (w >> 21) & 7);
}

void pru_disasm(uint32_t w, uint32_t pc, char *buf, int len)
{
	static const char *alu_n[16] = { "add", "adc", "sub", "suc", "lsl", "lsr", "rsb", "rsc",
		"and", "or", "xor", "not", "min", "max", "clr", "set" };
	static const char *qb_n[8] = { "?", "qblt", "qbeq", "qble", "qbgt", "qbne", "qbge", "qba" };
	char d[16], s1[16], s2[16];
	uint32_t top3 = w >> 29;

	reg_s(d, sizeof d, w & 0x1f, (w >> 5) & 7);
	reg_s(s1, sizeof s1, (w >> 8) & 0x1f, (w >> 13) & 7);
	op2_s(w, s2, sizeof s2);

	switch (top3) {
	case 0:
		snprintf(buf, len, "%s %s, %s, %s", alu_n[(w >> 25) & 0xf], d, s1, s2);
		return;
	case 1: {
		int sub = (w >> 25) & 0xf;
		char t[16];
		if (w & (1u << 24)) snprintf(t, sizeof t, "0x%04x", (w >> 8) & 0xffff);
		else reg_s(t, sizeof t, (w >> 16) & 0x1f, (w >> 21) & 7);
		switch (sub) {
		case 0: snprintf(buf, len, "jmp %s", t); return;
		case 1: snprintf(buf, len, "jal %s, %s", d, t); return;
		case 2: snprintf(buf, len, "ldi %s, 0x%04x", d, (w >> 8) & 0xffff); return;
		case 3: snprintf(buf, len, "lmbd %s, %s, %s", d, s1, s2); return;
		case 5: snprintf(buf, len, "halt"); return;
		case 15: snprintf(buf, len, "slp"); return;
		}
		break;
	}
	case 2: case 3: case 6: {
		int32_t off = (w & 0xff) | (((w >> 25) & 3) << 8);
		if (off & 0x200) off -= 0x400;
		const char *n = (top3 == 6) ? (((w >> 27) & 3) == 1 ? "qbbc" : "qbbs") : qb_n[(w >> 27) & 7];
		if (top3 != 6 && ((w >> 27) & 7) == 7) snprintf(buf, len, "qba 0x%04x", pc + off);
		else snprintf(buf, len, "%s 0x%04x, %s, %s", n, pc + off, s1, s2);
		return;
	}
	case 4: case 7: {
		uint32_t top4 = w >> 28;
		static const char *bn[16] = { [8] = "sbco", [9] = "lbco", [14] = "sbbo", [15] = "lbbo" };
		uint32_t utmp = ((w >> 21) & 0x70) | ((w >> 12) & 0x0e) | ((w >> 7) & 1);
		char l[8], base[8];
		if (utmp < 124) snprintf(l, sizeof l, "%u", utmp + 1); else snprintf(l, sizeof l, "r0.b%u", utmp - 124);
		snprintf(base, sizeof base, "%s%d", top4 >= 0xe ? "r" : "c", (w >> 8) & 0x1f);
		if (bn[top4]) {
			snprintf(buf, len, "%s r%d.b%d, %s, %s, %s", bn[top4], w & 0x1f, (w >> 5) & 3, base, s2, l);
			return;
		}
		break;
	}
	}
	snprintf(buf, len, ".word 0x%08x", w);
}
