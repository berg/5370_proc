// Behavioral model of the HP 5370 as seen from the processor-board bus connector.
// Addresses are the 7-bit device-space addresses (0x00..0x7f) decoded by the board.

#ifndef _EMU_HP5370_H_
#define _EMU_HP5370_H_

#include <stdint.h>
#include <stdbool.h>

void hp_init(void);
void hp_set_reset(bool asserted);			// LRST
uint8_t hp_bus_read(uint8_t addr);
void hp_bus_write(uint8_t addr, uint8_t data);
bool hp_irq(void);							// level of IRQ (true = asserted)
bool hp_nmi(void);
void hp_tick(uint64_t now_us);

// front panel / environment
int hp_key(const char *name, int hold_ms);	// returns 0 or -1 if unknown key name
void hp_power(bool on);
void hp_display_text(char *buf, int len);	// 7-segment digits as text
void hp_leds_text(char *buf, int len);		// lit annunciator/key LEDs
void hp_stats(char *buf, int len);
const char *hp_key_names(void);

// called by the model when the display changes (for logging)
extern void (*hp_display_changed)(void);

#endif
