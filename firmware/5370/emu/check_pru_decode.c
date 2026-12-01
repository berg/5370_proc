// Check emu/pru.c's decoder against pasm's listing for every instruction: check_pru_decode <bin> <lst> [v]
#include "pru.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
int main(int argc, char **argv) {
	FILE *f = fopen(argv[1], "rb"); uint32_t w[4096]; int n = fread(w, 4, 4096, f); fclose(f);
	FILE *l = fopen(argv[2], "r"); char line[512]; int checked = 0, bad = 0, seen[4096] = {0};
	while (fgets(line, sizeof line, l)) {
		unsigned a, op; char mn[32] = "";
		char *p = strstr(line, ") : 0x"); if (!p) continue;
		if (sscanf(p, ") : 0x%x = 0x%x : %31s", &a, &op, mn) != 3) continue;
		char mine[96]; pru_disasm(w[a], a, mine, sizeof mine);
		char mm[32]; sscanf(mine, "%31s", mm);
		// pasm prints pseudo-ops by their source name
		int ok = op == w[a] && (!strcmp(mn, mm) || (!strcmp(mn, "mov") && (!strcmp(mm, "ldi") || !strcmp(mm, "add") || !strcmp(mm, "or"))));
		seen[a] = 1; checked++;
		if (!ok) { bad++; printf("MISMATCH 0x%04x 0x%08x pasm: %s mine: %s", a, op, mn, mine); fputs("\n", stdout); }
		if (argc > 3) printf("0x%04x %-40s | %s", a, mine, strchr(p + 4, ':') + 2);
	}
	for (int a = 0; a < n; a++) if (!seen[a]) { bad++; printf("word 0x%04x not in listing\n", a); }
	printf("%d/%d instructions checked, %d mismatches\n", checked, n, bad);
	return bad != 0;
}
