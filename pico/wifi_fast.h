/* A faster Wi-Fi join, the same file in picoos (src/), the player and the browser (pico/). The router, channel and
 * address of the last join are kept at 0x30F000, apart from the saved name and password. The first join after a start
 * uses them: no search for the router (0.7 s) and no new address from scratch (2.5 s). Any later join is a full one,
 * so a changed router is found by the program's own retry. */
#ifndef WIFI_FAST_H
#define WIFI_FAST_H
#include <string.h>
#include "pico/cyw43_arch.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "lwip/dhcp.h"
#include "lwip/prot/dhcp.h"

#define FAST_AT 0x30F000u
struct wifi_fast { char magic[4]; char ssid[33]; uint8_t bssid[6], channel; ip4_addr_t ip; };
static struct wifi_fast fast_now; /* what this join will keep */
static char fast_used, fast_asked, fast_pending, fast_pass[65];

/* Starts joining, does not wait. "" = open. 0 = started. */
static inline int wifi_fast_join(const char *ssid, const char *pass)
{
    struct wifi_fast was;
    memcpy(&was, (const void *)(XIP_BASE + FAST_AT), sizeof was);
    int fast = !fast_used && !memcmp(was.magic, "FST1", 4) && !strncmp(was.ssid, ssid, sizeof was.ssid);
    uint32_t auth = pass[0] ? CYW43_AUTH_WPA2_MIXED_PSK : CYW43_AUTH_OPEN;
    cyw43_arch_lwip_begin();
    struct dhcp *d = netif_dhcp_data(&cyw43_state.netif[CYW43_ITF_STA]);
    if (d && fast) { /* when the link comes up lwIP asks for this address again; a "no" from the router starts over */
        ip4_addr_copy(d->offered_ip_addr, was.ip);
        d->state = DHCP_STATE_BOUND;
    } else if (d && fast_asked) {
        d->state = DHCP_STATE_INIT; /* the fast try never came up: forget its address */
    }
    cyw43_arch_lwip_end();
    fast_used = fast_pending = 1;
    fast_asked = fast;
    memset(&fast_now, 0, sizeof fast_now);
    memcpy(fast_now.ssid, ssid, strnlen(ssid, sizeof fast_now.ssid - 1));
    memset(fast_pass, 0, sizeof fast_pass);
    memcpy(fast_pass, pass, strnlen(pass, sizeof fast_pass - 1));
    if (fast)
        return cyw43_wifi_join(&cyw43_state, strlen(ssid), (const uint8_t *)ssid, strlen(pass), (const uint8_t *)pass,
                               auth, was.bssid, was.channel);
    return cyw43_arch_wifi_connect_async(ssid, pass[0] ? pass : NULL, auth);
}

/* Call now and then. A fast try that failed goes on as a full join at once. Once a join is up, keeps it (writes flash
 * only if something changed; the other core must be idle). */
static inline void wifi_fast_poll(void)
{
    if (!fast_pending)
        return;
    int link = cyw43_tcpip_link_status(&cyw43_state, CYW43_ITF_STA);
    if (fast_asked && link < 0) {
        char ssid[33], pass[65];
        memcpy(ssid, fast_now.ssid, sizeof ssid);
        memcpy(pass, fast_pass, sizeof pass);
        wifi_fast_join(ssid, pass);
    }
    if (link != CYW43_LINK_UP)
        return;
    fast_pending = fast_asked = 0;
    uint8_t channel[12] = { 0 }; /* the driver's channel_info: the first word is the channel in use */
    if (cyw43_wifi_get_bssid(&cyw43_state, fast_now.bssid) ||
        cyw43_ioctl(&cyw43_state, CYW43_IOCTL_GET_CHANNEL, sizeof channel, channel, CYW43_ITF_STA) || !channel[0])
        return;
    fast_now.channel = channel[0];
    ip4_addr_copy(fast_now.ip, *netif_ip4_addr(&cyw43_state.netif[CYW43_ITF_STA]));
    memcpy(fast_now.magic, "FST1", 4);
    if (!memcmp((const void *)(XIP_BASE + FAST_AT), &fast_now, sizeof fast_now))
        return;
    static uint8_t page[FLASH_PAGE_SIZE];
    memset(page, 0xFF, sizeof page);
    memcpy(page, &fast_now, sizeof fast_now);
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(FAST_AT, FLASH_SECTOR_SIZE);
    flash_range_program(FAST_AT, page, sizeof page);
    restore_interrupts(irq);
}
#endif
