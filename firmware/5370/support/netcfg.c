// Network configuration of eth0 from the front-panel menu settings. See netcfg.h.

#include "netcfg.h"
#include "misc.h"

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define NETWORKD_DIR	"/run/systemd/network"
#define NETWORKD_FILE	NETWORKD_DIR "/00-hp5370-eth0.network"	// sorts before the image's eth0.network

int netcfg_run(const char *const argv[])
{
	pid_t pid;
	int status;

	if (posix_spawnp(&pid, argv[0], NULL, NULL, (char *const *) argv, environ) != 0) {
		lprintf("can't run %s: %s\n", argv[0], strerror(errno));
		return -1;
	}
	if (waitpid(pid, &status, 0) < 0) return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool have_networkd(void)
{
	struct stat st;
	return stat("/run/systemd/netif", &st) == 0 && S_ISDIR(st.st_mode);	// created by systemd-networkd
}

static int prefix_len(const int nm[4])
{
	u4_t m = ((u4_t) nm[0] << 24) | (nm[1] << 16) | (nm[2] << 8) | nm[3];
	int n = 0;
	while (m & 0x80000000) { n++; m <<= 1; }
	return n;
}

static bool valid_quad(const int q[4])
{
	int i;
	for (i = 0; i < 4; i++) if (q[i] < 0 || q[i] > 255) return FALSE;
	return TRUE;
}

void netcfg_apply(bool dhcp, const int ip[4], const int nm[4], const int gw[4])
{
	if (!dhcp && (!valid_quad(ip) || !valid_quad(nm) || !valid_quad(gw))) {
		lprintf("netcfg: invalid static address, leaving network alone\n");
		return;
	}

	if (have_networkd()) {
		if (dhcp) {
			if (unlink(NETWORKD_FILE) != 0) return;		// nothing of ours to undo
			lprintf("netcfg: eth0 back to the system's (DHCP) configuration\n");
		} else {
			FILE *fp;
			mkdir(NETWORKD_DIR, 0755);
			if ((fp = fopen(NETWORKD_FILE ".tmp", "w")) == NULL) {
				lprintf("netcfg: %s: %s\n", NETWORKD_FILE, strerror(errno));
				return;
			}
			fprintf(fp, "# written by hp5370d from the front-panel IP settings; removed in DHCP mode\n"
				"[Match]\nName=eth0\n\n[Network]\nDHCP=no\nAddress=%d.%d.%d.%d/%d\n",
				ip[0], ip[1], ip[2], ip[3], prefix_len(nm));
			if (gw[0] || gw[1] || gw[2] || gw[3])
				fprintf(fp, "Gateway=%d.%d.%d.%d\n", gw[0], gw[1], gw[2], gw[3]);
			fclose(fp);
			rename(NETWORKD_FILE ".tmp", NETWORKD_FILE);
			lprintf("netcfg: eth0 static %d.%d.%d.%d/%d via networkd\n", ip[0], ip[1], ip[2], ip[3], prefix_len(nm));
		}
		const char *reload[] = { "networkctl", "reload", NULL };
		const char *reconf[] = { "networkctl", "reconfigure", "eth0", NULL };
		netcfg_run(reload);
		netcfg_run(reconf);
		return;
	}

	// pre-systemd-networkd images (Angstrom, Debian 7): configure the interface directly
	if (dhcp) return;
	char a[20], m[20], g[20];
	snprintf(a, sizeof a, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
	snprintf(m, sizeof m, "%d.%d.%d.%d", nm[0], nm[1], nm[2], nm[3]);
	snprintf(g, sizeof g, "%d.%d.%d.%d", gw[0], gw[1], gw[2], gw[3]);
	const char *ifc[] = { "ifconfig", "eth0", a, "netmask", m, NULL };
	const char *rt[] = { "route", "add", "default", g, NULL };
	netcfg_run(ifc);
	netcfg_run(rt);
}
