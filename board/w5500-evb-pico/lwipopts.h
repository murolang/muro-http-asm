#ifndef MURO_HTTP_LWIPOPTS_H
#define MURO_HTTP_LWIPOPTS_H

#include <stdint.h>

/* W5500-EVB-Pico lwIP configuration: NO_SYS=1, raw API, static pools only,
   zero heap. Enables DHCP (unless BOARD_STATIC_IP is set) and ICMP ping so
   the board works plug-and-play on any Ethernet LAN. */

uint32_t rp2040_rand32(void);
#define LWIP_RAND() rp2040_rand32()

#define NO_SYS 1
#define SYS_LIGHTWEIGHT_PROT 0
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
#define LWIP_COMPAT_SOCKETS 0
#define LWIP_TIMERS 1
#define LWIP_TCPIP_CORE_LOCKING 0

#define LWIP_IPV4 1
#define LWIP_IPV6 0
#define LWIP_ARP 1
#define LWIP_ICMP 1
#define LWIP_TCP 1
#ifdef BOARD_STATIC_IP
#define LWIP_UDP 0
#define LWIP_DHCP 0
#else
#define LWIP_UDP 1
#define LWIP_DHCP 1
/* Skip 3x ARP conflict probe delay and acd.c to stay inside the 64 KiB RAM
   and 128 KiB flash budgets while getting leases promptly. */
#define LWIP_DHCP_DOES_ACD_CHECK 0
#endif
#define LWIP_AUTOIP 0
#define LWIP_IGMP 0
#define LWIP_DNS 0
#define LWIP_RAW 0
#define IP_FORWARD 0
#define IP_FRAG 0
#define IP_REASSEMBLY 0
#define LWIP_SINGLE_NETIF 1
#define LWIP_NETIF_HOSTNAME 0
#define LWIP_NETIF_STATUS_CALLBACK 0
#define LWIP_NETIF_LINK_CALLBACK 0

#define MEM_LIBC_MALLOC 0
#define MEMP_MEM_MALLOC 0
#define MEM_USE_POOLS 1
#define MEM_USE_POOLS_TRY_BIGGER_POOL 1
#define MEMP_USE_CUSTOM_POOLS 1
#define MEM_ALIGNMENT 4

#define MEMP_NUM_PBUF 8
#define MEMP_NUM_UDP_PCB 2
#define MEMP_NUM_TCP_PCB 5
#define MEMP_NUM_TCP_PCB_LISTEN 1
#define MEMP_NUM_TCP_SEG 12
#define MEMP_NUM_ARP_QUEUE 4
#define MEMP_NUM_SYS_TIMEOUT 12
#define PBUF_POOL_SIZE 8
#define PBUF_POOL_BUFSIZE 640

#define TCP_MSS 536
#define TCP_WND (2 * TCP_MSS)
#define TCP_SND_BUF (2 * TCP_MSS)
#define TCP_SND_QUEUELEN 8
#define TCP_LISTEN_BACKLOG 0
#define LWIP_TCP_KEEPALIVE 0
#define LWIP_TCP_TIMESTAMPS 0
#define LWIP_TCP_SACK_OUT 0
/* Same 400-byte write chunking as MPS2 so tcp_write fits the 512-byte pool. */
#define TCP_OVERSIZE 0

#define LWIP_STATS 0
#define LWIP_DEBUG 0
#define LWIP_NOASSERT
#define LWIP_PROVIDE_ERRNO 0
#define CHECKSUM_GEN_IP 1
#define CHECKSUM_GEN_ICMP 1
#define CHECKSUM_GEN_TCP 1
#define CHECKSUM_GEN_UDP 1
#define CHECKSUM_CHECK_IP 1
#define CHECKSUM_CHECK_ICMP 1
#define CHECKSUM_CHECK_TCP 1
#define CHECKSUM_CHECK_UDP 1

#endif
