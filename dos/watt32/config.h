/* Watt-32 options for DOSAGENT, in place of Watt-32's src/config.h.
 *
 * wattcp.h includes "config.h" from Watt-32's own src directory, which no
 * -I option can override. So the Makefile passes this file with -include:
 * it takes the same include guard, and the original is then skipped.
 *
 * DOSAGENT needs DHCP/BOOTP, the BIND resolver, fragment reassembly and
 * the BSD socket API (net.c: socket, connect, send, recv, select_s,
 * closesocket, gethostbyname). Left out, compared with the stock djgpp
 * build: DEBUG (the DEBUG.* packet traces in WATTCP.CFG, which also need
 * dbug_init(); the plain DEBUG = n key is separate and still works),
 * GZIP, IPV6, IDNA, STATISTICS, LANGUAGE, TCP_MD5, DYNIP_CLI, TFTP,
 * MULTICAST, PROFILER, ECHO_DISC, RARP, LOOPBACK, DEAD_GWD and FSEXT
 * (sockets as djgpp file handles; net.c uses the socket calls only). */
#ifndef _w32_CONFIG_H
#define _w32_CONFIG_H

#define USE_BOOTP
#define USE_DHCP
#define USE_FRAGMENTS
#define USE_BIND
#define USE_BSD_API
#define USE_BSD_FATAL
#define USE_FAST_PKT

#endif
