/* lwIP settings, after pico-examples. No sockets, no OS threads. */
#ifndef LWIPOPTS_H
#define LWIPOPTS_H
#include <stddef.h>

#define NO_SYS 1
#define LWIP_SOCKET 0
#define LWIP_NETCONN 0
/* The data of packets is on the heap, taken when needed: net_malloc() and net_packet_in() (plat_pico.c) hold the limits. The small
 * pools (timers, connections) stay fixed: lwIP loses a timer for good if there is no memory for it. */
#define MEM_CUSTOM_ALLOCATOR 1
#define MEM_CUSTOM_MALLOC net_malloc
#define MEM_CUSTOM_CALLOC net_calloc
#define MEM_CUSTOM_FREE net_free
void *net_malloc(size_t n);
void *net_calloc(size_t count, size_t n);
void net_free(void *p);
#define PBUF_POOL_SIZE 0 /* only the Wi-Fi driver used it; it calls net_packet_in() now (CMakeLists.txt) */
#define MEM_ALIGNMENT 4
#define MEMP_NUM_TCP_SEG 32
#define MEMP_NUM_ARP_QUEUE 10
#define LWIP_ARP 1
#define LWIP_ETHERNET 1
#define LWIP_IPV4 1
#define LWIP_ICMP 1
#define LWIP_RAW 1
#define LWIP_UDP 1
#define LWIP_TCP 1 /* for SSH */
#define LWIP_TCP_KEEPALIVE 1
#define SO_REUSE 1 /* share can listen again at once */
#define TCP_MSS 1460
#define TCP_WND (16 * TCP_MSS) /* video arrives faster */
/* lwIP sends a lost request or lost data again only after its clock says so: ticks of 500 ms, seconds in all, and a
 * video stood still that long. With the radio shared with Bluetooth such losses happen, so the clock runs 2.5x as fast */
#define TCP_TMR_INTERVAL 100
#define TCP_SND_BUF (8 * TCP_MSS)
#define TCP_SND_QUEUELEN ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))
#define LWIP_DHCP 1
#define DHCP_DOES_ARP_CHECK 0
#define LWIP_DHCP_DOES_ACD_CHECK 0
#define LWIP_DNS 1
#define LWIP_DNS_SUPPORT_MDNS_QUERIES 1 /* names like my-mac.local */
#define LWIP_NETIF_STATUS_CALLBACK 1
#define LWIP_NETIF_LINK_CALLBACK 1
#define LWIP_NETIF_HOSTNAME 1
#define LWIP_NETIF_TX_SINGLE_PBUF 1
#define LWIP_CHKSUM_ALGORITHM 3
#define LWIP_STATS 0

#endif
