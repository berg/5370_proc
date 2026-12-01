// PRU (AM335x PRU-ICSS, PASM "V3" core) instruction-set emulator
// Encodings follow pru/pasm/pasmop.c, which assembles pru_realtime.bin.

#ifndef _EMU_PRU_H_
#define _EMU_PRU_H_

#include <stdint.h>
#include <stdbool.h>

typedef struct pru_s pru_t;

// memory interface supplied by the SoC model; addresses are in the PRU's view
// (local 0x0..0x7ffff = PRU-ICSS, anything else = L3/L4 global bus)
typedef struct {
	uint32_t (*read32)(void *ctx, uint32_t addr);
	void (*write32)(void *ctx, uint32_t addr, uint32_t data);
	uint8_t (*read8)(void *ctx, uint32_t addr);
	void (*write8)(void *ctx, uint32_t addr, uint8_t data);
	void *ctx;
} pru_bus_t;

struct pru_s {
	uint32_t r[32];
	uint32_t pc;			// word address in IRAM
	bool carry;
	bool halted;
	const uint32_t *iram;	// instruction RAM (words)
	uint32_t iram_words;
	pru_bus_t bus;
	uint64_t insns;			// instructions executed
	uint64_t cycles;		// approximate PRU cycles (5 ns each), including skipped delay loops
	char err[160];			// set on illegal instruction etc.
	bool fast_loops;		// collapse "sub rX,rX,1 / qbne back,rX,0" delay loops
};

void pru_reset(pru_t *p, uint32_t pc);
// run up to n instructions; returns number executed (stops early on halt/error)
int pru_run(pru_t *p, int n);
// disassemble one instruction word at word address 'pc' into buf
void pru_disasm(uint32_t op, uint32_t pc, char *buf, int len);

#endif
