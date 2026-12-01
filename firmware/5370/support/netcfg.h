#ifndef _NETCFG_H_
#define _NETCFG_H_

#include "boot.h"

// Apply the front-panel network setting to eth0.
// On systemd-networkd systems this writes (static) or removes (DHCP) a runtime .network file in
// /run/systemd/network and asks networkd to reconfigure eth0; on older systems it falls back to
// ifconfig/route. No shell is involved either way.
void netcfg_apply(bool dhcp, const int ip[4], const int nm[4], const int gw[4]);

// run a command (argv[0] looked up in PATH) without a shell; returns its exit status or -1
int netcfg_run(const char *const argv[]);

#endif
