/* A Classic Bluetooth keyboard, and the pairing of headphones for sound (sound_pico.c plays to them), with BTstack. Its keys reach the OS as a stdio driver, next to USB.
 * BTstack runs from the radio's background interrupt; calls from the program take the lwIP lock, which is the same one.
 * Only `bt` accepts a new device: at any other time pairing is refused, or anyone near could type here. */
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "btstack_tlv.h"
#include "hardware/sync.h"
#include "pico/btstack_flash_bank.h"
#include "pico/cyw43_arch.h"
#include "pico/stdio/driver.h"
#include "pico/stdlib.h"

#include "bt_pico.h"
#include "hidkeys.h"
#include "plat.h"
#include "sound.h"

#define LOOK_UNITS 5 /* x 1.28 s, one round of looking */
#define SOUND_TAG 0x50534E44u /* "PSND", in BTstack's flash bank next to the link keys */

static struct {
    int on, working;
    volatile int state;
    int pairing;           /* a new keyboard may come in */
    int want;              /* once the chip works: 1 look, 2 connect to `addr` */
    int found, described;
    bd_addr_t addr;        /* the saved keyboard, or the one being paired */
    uint16_t cid;
    unsigned long code;
    char name[32];
} bt;
static uint8_t descriptor[1024];

struct headphones {
    uint8_t addr[6];
    char name[32];
};
static struct {
    volatile int state;    /* PLAT_BT_*, while `bt sound` pairs */
    int want, rssi, found;
    struct headphones new;
} pairing;

static unsigned now(void) { return to_ms_since_boot(get_absolute_time()); }

/* ---- keys ---- */

static int in_chars(char *buf, int len)
{
    int n = 0, c;
    uint32_t irq = save_and_disable_interrupts(); /* reports come from an interrupt */
    while (n < len && (c = hidkeys_get(now())) >= 0)
        buf[n++] = (char)c;
    restore_interrupts(irq);
    return n ? n : PICO_ERROR_NO_DATA;
}

static stdio_driver_t keys_driver = { .in_chars = in_chars };

static void report(const uint8_t *p, uint16_t n)
{
    uint8_t mods = 0, keys[HIDKEYS_MAX] = { 0 };
    int count = 0, ours = 0;
    if (n < 2 || p[0] != 0xA1)
        return;
    if (!bt.described) { /* until its description arrives: the boot layout, which most keyboards use anyway */
        if (n != 10 || p[1] != 1)
            return;
        hidkeys_report(p[2], p + 4, now());
        return;
    }
    btstack_hid_parser_t parser;
    btstack_hid_parser_init(&parser, hid_descriptor_storage_get_descriptor_data(bt.cid),
                            hid_descriptor_storage_get_descriptor_len(bt.cid), HID_REPORT_TYPE_INPUT, p + 1, n - 1);
    while (btstack_hid_parser_has_more(&parser)) {
        uint16_t page, usage;
        int32_t value;
        btstack_hid_parser_get_field(&parser, &page, &usage, &value);
        if (page != 7)
            continue; /* volume and other media keys */
        ours = 1;
        if (!value)
            continue;
        if (usage >= 0xE0 && usage <= 0xE7)
            mods |= (uint8_t)(1u << (usage - 0xE0));
        else if (usage && usage < 0xE0 && count < HIDKEYS_MAX)
            keys[count++] = (uint8_t)usage;
    }
    if (ours)
        hidkeys_report(mods, keys, now());
}

/* ---- headphones ---- */

static int headphones(struct headphones *h)
{
    const btstack_tlv_t *tlv;
    void *context;
    btstack_tlv_get_instance(&tlv, &context);
    return tlv && tlv->get_tag(context, SOUND_TAG, (uint8_t *)h, sizeof *h) == sizeof *h;
}

int bt_sound_saved(uint8_t addr[6], char name[32])
{
    struct headphones h;
    if (!headphones(&h))
        return 0;
    memcpy(addr, h.addr, 6);
    memcpy(name, h.name, sizeof h.name);
    return 1;
}

static int is_headphones(const uint8_t *addr)
{
    struct headphones h;
    return headphones(&h) && !memcmp(h.addr, addr, 6);
}

/* ---- connection (all below runs in the interrupt or under the lock) ---- */

static int saved(bd_addr_t out) /* the keyboard: a key that is not the headphones' */
{
    btstack_link_key_iterator_t it;
    bd_addr_t who;
    link_key_t key;
    link_key_type_t type;
    int have = 0;
    if (!gap_link_key_iterator_init(&it))
        return 0;
    while (!have && gap_link_key_iterator_get_next(&it, who, key, &type))
        if (!is_headphones(who)) {
            bd_addr_copy(out, who);
            have = 1;
        }
    gap_link_key_iterator_done(&it);
    return have;
}

static void end_pairing(int state)
{
    bt.pairing = 0;
    gap_set_bondable_mode(0);
    bt.state = state;
}

static void connect(void)
{
    bt.state = PLAT_BT_JOINING;
    bt.described = 0;
    /* the fallback calls a silent keyboard a second time, and Wi-Fi waits meanwhile: only for a new keyboard */
    if (hid_host_connect(bt.addr, bt.pairing ? HID_PROTOCOL_MODE_REPORT_WITH_FALLBACK_TO_BOOT : HID_PROTOCOL_MODE_REPORT, &bt.cid)
        != ERROR_CODE_SUCCESS)
        end_pairing(PLAT_BT_FAILED);
}

static void go(void)
{
    if (bt.working && pairing.want) {
        pairing.want = 0;
        gap_inquiry_start(LOOK_UNITS);
    }
    int want = bt.want;
    if (!bt.working || !want)
        return;
    bt.want = 0;
    if (want == 1) {
        bt.found = 0;
        gap_inquiry_start(LOOK_UNITS);
    } else {
        connect();
    }
}

static void name_of(const uint8_t *e, bd_addr_t addr, char *out, size_t size)
{
    size_t n = 0;
    if (gap_event_inquiry_result_get_name_available(e)) {
        const uint8_t *name = gap_event_inquiry_result_get_name(e);
        for (int i = 0; i < gap_event_inquiry_result_get_name_len(e) && n + 1 < size; i++)
            if (name[i] >= ' ' && name[i] < 127)
                out[n++] = (char)name[i];
    }
    out[n] = '\0';
    if (!n)
        snprintf(out, size, "%s", bd_addr_to_str(addr));
}

/* The nearest audio device of one round of looking. */
static void seen_sound(const uint8_t *e)
{
    if ((gap_event_inquiry_result_get_class_of_device(e) & 0x1F00) != 0x0400)
        return; /* not audio or video */
    int rssi = gap_event_inquiry_result_get_rssi_available(e) ? (int8_t)gap_event_inquiry_result_get_rssi(e) : -127;
    if (pairing.found && rssi <= pairing.rssi)
        return;
    pairing.found = 1;
    pairing.rssi = rssi;
    gap_event_inquiry_result_get_bd_addr(e, pairing.new.addr);
    name_of(e, pairing.new.addr, pairing.new.name, sizeof pairing.new.name);
}

static void looked(void)
{
    if (!pairing.found) {
        gap_inquiry_start(LOOK_UNITS);
        return;
    }
    pairing.state = PLAT_BT_JOINING;
    gap_set_bondable_mode(1);
    if (gap_dedicated_bonding(pairing.new.addr, 0))
        pairing.state = PLAT_BT_FAILED;
}

/* Pairing connects, makes the key and hangs up. A key that is not kept goes, or it would pass for the keyboard's. */
static void bonded(const uint8_t *e)
{
    const btstack_tlv_t *tlv;
    void *context;
    struct headphones old;
    btstack_tlv_get_instance(&tlv, &context);
    int had = headphones(&old), same = had && !memcmp(old.addr, pairing.new.addr, 6);
    int keep = pairing.state == PLAT_BT_JOINING && e[2] == ERROR_CODE_SUCCESS && tlv
        && !tlv->store_tag(context, SOUND_TAG, (const uint8_t *)&pairing.new, sizeof pairing.new);
    gap_set_bondable_mode(0);
    if (keep && had && !same)
        gap_drop_link_key_for_bd_addr(old.addr);
    if (!keep && !same)
        gap_drop_link_key_for_bd_addr(pairing.new.addr);
    if (pairing.state == PLAT_BT_JOINING)
        pairing.state = keep ? PLAT_BT_UP : PLAT_BT_FAILED;
}

/* 1: `who` is what we are pairing with right now. */
static int asked_for(bd_addr_t who)
{
    return (bt.pairing && !bd_addr_cmp(who, bt.addr))
        || (pairing.state == PLAT_BT_JOINING && !bd_addr_cmp(who, pairing.new.addr));
}

/* Only what is saved, or what we are pairing with, may call us. Anyone else gets no connection: each takes memory. */
static int may_connect(bd_addr_t who, hci_link_type_t link)
{
    link_key_t key;
    link_key_type_t type;
    return link == HCI_LINK_TYPE_ACL && (asked_for(who) || gap_get_link_key_for_bd_addr(who, key, &type));
}

static void seen(const uint8_t *e)
{
    uint32_t kind = gap_event_inquiry_result_get_class_of_device(e);
    if (bt.found || bt.state != PLAT_BT_LOOKING || (kind & 0x1F00) != 0x0500 || !(kind & 0x40))
        return; /* not a keyboard */
    bt.found = 1;
    gap_event_inquiry_result_get_bd_addr(e, bt.addr);
    name_of(e, bt.addr, bt.name, sizeof bt.name);
    gap_inquiry_stop(); /* INQUIRY_COMPLETE follows */
}

static void opened(const uint8_t *e)
{
    uint8_t status = hid_subevent_connection_opened_get_status(e);
    if (bt.state == PLAT_BT_LOOKING || bt.state == PLAT_BT_NONE)
        return; /* a keyboard that was turned away */
    if (status != ERROR_CODE_SUCCESS) {
        if (bt.state != PLAT_BT_UP)
            end_pairing(bt.pairing || bt.state == PLAT_BT_JOINING ? PLAT_BT_FAILED : PLAT_BT_WAITING);
        return;
    }
    bt.cid = hid_subevent_connection_opened_get_hid_cid(e);
    if (bt.pairing) { /* one keyboard is remembered: the last paired */
        bd_addr_t old;
        for (int i = 0; i < NVM_NUM_LINK_KEYS; i++) {
            btstack_link_key_iterator_t it;
            link_key_t key;
            link_key_type_t type;
            int other = 0;
            if (!gap_link_key_iterator_init(&it))
                break;
            while (!other && gap_link_key_iterator_get_next(&it, old, key, &type))
                other = bd_addr_cmp(old, bt.addr) && !is_headphones(old);
            gap_link_key_iterator_done(&it);
            if (!other)
                break;
            gap_drop_link_key_for_bd_addr(old);
        }
    }
    end_pairing(PLAT_BT_UP);
}

static void on_hid(const uint8_t *e)
{
    bd_addr_t who;
    uint16_t cid;
    switch (hci_event_hid_meta_get_subevent_code(e)) {
    case HID_SUBEVENT_INCOMING_CONNECTION:
        cid = hid_subevent_incoming_connection_get_hid_cid(e);
        hid_subevent_incoming_connection_get_address(e, who);
        if (bt.state == PLAT_BT_NONE || bt.state == PLAT_BT_LOOKING || bd_addr_cmp(who, bt.addr)) {
            hid_host_decline_connection(cid);
        } else {
            bt.described = 0;
            hid_host_accept_connection(cid, HID_PROTOCOL_MODE_REPORT_WITH_FALLBACK_TO_BOOT);
        }
        break;
    case HID_SUBEVENT_CONNECTION_OPENED:
        opened(e);
        break;
    case HID_SUBEVENT_DESCRIPTOR_AVAILABLE:
        bt.described = hid_subevent_descriptor_available_get_status(e) == ERROR_CODE_SUCCESS;
        break;
    case HID_SUBEVENT_REPORT:
        if (bt.state == PLAT_BT_UP && hid_subevent_report_get_hid_cid(e) == bt.cid)
            report(hid_subevent_report_get_report(e), hid_subevent_report_get_report_len(e));
        break;
    case HID_SUBEVENT_CONNECTION_CLOSED:
        if (hid_subevent_connection_closed_get_hid_cid(e) != bt.cid)
            break;
        hidkeys_release();
        bt.described = 0;
        if (bt.state == PLAT_BT_UP)
            bt.state = PLAT_BT_WAITING; /* it went to sleep; a key brings it back */
        break;
    default:
        break;
    }
}

static void on_packet(uint8_t type, uint16_t channel, uint8_t *e, uint16_t size)
{
    bd_addr_t who;
    (void)channel;
    (void)size;
    if (type != HCI_EVENT_PACKET)
        return;
    switch (hci_event_packet_get_type(e)) {
    case BTSTACK_EVENT_STATE:
        bt.working = btstack_event_state_get_state(e) == HCI_STATE_WORKING;
        go();
        break;
    case GAP_EVENT_INQUIRY_RESULT:
        if (pairing.state == PLAT_BT_LOOKING)
            seen_sound(e);
        else
            seen(e);
        break;
    case GAP_EVENT_DEDICATED_BONDING_COMPLETED:
        bonded(e);
        break;
    case GAP_EVENT_INQUIRY_COMPLETE:
        if (pairing.state == PLAT_BT_LOOKING) {
            looked();
            break;
        }
        if (bt.state != PLAT_BT_LOOKING)
            break;
        if (bt.found) {
            gap_drop_link_key_for_bd_addr(bt.addr); /* it may have forgotten us */
            connect();
        } else {
            gap_inquiry_start(LOOK_UNITS);
        }
        break;
    case HCI_EVENT_PIN_CODE_REQUEST: /* keyboards from before 2007 */
        hci_event_pin_code_request_get_bd_addr(e, who);
        if (!asked_for(who)) {
            gap_pin_code_negative(who);
            break;
        }
        if (bt.pairing) {
            bt.code = 0;
            bt.state = PLAT_BT_CODE;
        }
        gap_pin_code_response(who, "0000");
        break;
    case HCI_EVENT_USER_PASSKEY_NOTIFICATION:
        if (bt.pairing) {
            bt.code = hci_event_user_passkey_notification_get_numeric_value(e);
            bt.state = PLAT_BT_CODE;
        }
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        hci_event_user_confirmation_request_get_bd_addr(e, who);
        if (asked_for(who))
            gap_ssp_confirmation_response(who);
        else
            gap_ssp_confirmation_negative(who);
        break;
    case HCI_EVENT_HID_META:
        on_hid(e);
        break;
    default:
        break;
    }
}

int bt_on(void)
{
    static btstack_packet_callback_registration_t events;
    if (bt.on)
        return 1;
    if (!pico_radio_on())
        return 0;
    cyw43_arch_lwip_begin();
    gap_set_security_level(LEVEL_2); /* encrypted; before the services take it */
    l2cap_init();
    hid_host_init(descriptor, sizeof descriptor);
    hid_host_register_packet_handler(on_packet);
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_SNIFF_MODE | LM_LINK_POLICY_ENABLE_ROLE_SWITCH);
    hci_set_master_slave_policy(HCI_ROLE_MASTER);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR); /* answers carry the name */
    gap_set_local_name("picoos");
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_DISPLAY_ONLY);
    gap_ssp_set_auto_accept(0);
    gap_set_bondable_mode(0);
    gap_discoverable_control(0);
    gap_register_classic_connection_filter(may_connect);
    gap_connectable_control(1);
    events.callback = on_packet;
    hci_add_event_handler(&events);
    bt.state = saved(bt.addr) ? PLAT_BT_WAITING : PLAT_BT_NONE;
    int bad = hci_power_control(HCI_POWER_ON);
    cyw43_arch_lwip_end();
    if (!bad)
        stdio_set_driver_enabled(&keys_driver, true);
    bt.on = !bad;
    return bt.on;
}

void bt_services(void)
{
    static int on;
    if (!on) {
        sdp_init(); /* a second one would give out the same handles again */
        rfcomm_init();
    }
    on = 1;
}

void bt_boot(void)
{
    /* BTstack's saved pairing starts with the letters BTL; without one the radio stays as it was */
    const char *p = (const char *)(XIP_BASE + PICO_FLASH_BANK_STORAGE_OFFSET), *end = p + PICO_FLASH_BANK_TOTAL_SIZE - 3;
    while (p < end && memcmp(p, "BTL", 3))
        p++;
    if (p < end)
        bt_on();
}

void bt_bye(void)
{
    if (!bt.on || bt.state != PLAT_BT_UP)
        return;
    cyw43_arch_lwip_begin();
    hid_host_disconnect(bt.cid);
    cyw43_arch_lwip_end();
    for (int i = 0; i < 50 && bt.state == PLAT_BT_UP; i++) {
        busy_wait_ms(10);
    }
}

/* ---- plat.h ---- */

int plat_bt_state(char *name, size_t n, unsigned long *code)
{
    if (!bt.on && !bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    int state = bt.state;
    snprintf(name, n, "%s", bt.name[0] ? bt.name : "the keyboard");
    *code = bt.code;
    cyw43_arch_lwip_end();
    return state;
}

int plat_bt_now(void) { return bt.on ? bt.state : PLAT_BT_NONE; }

int plat_bt_start(int pair)
{
    if (!bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    if (pair) {
        if (bt.state == PLAT_BT_UP)
            hid_host_disconnect(bt.cid);
        hidkeys_release(); /* the Enter of `bt pair` never comes up again */
        bt.pairing = 1;
        gap_set_bondable_mode(1);
        bt.state = PLAT_BT_LOOKING;
        bt.name[0] = '\0';
        bt.want = 1;
        go();
    } else if (bt.state == PLAT_BT_WAITING || bt.state == PLAT_BT_FAILED) {
        bt.state = PLAT_BT_JOINING;
        bt.want = 2;
        go();
    }
    cyw43_arch_lwip_end();
    return PLAT_OK;
}

void plat_bt_stop(void)
{
    cyw43_arch_lwip_begin();
    bt.want = 0;
    if (bt.state == PLAT_BT_LOOKING)
        gap_inquiry_stop();
    else if (bt.state == PLAT_BT_JOINING || bt.state == PLAT_BT_CODE)
        hid_host_disconnect(bt.cid);
    if (bt.state != PLAT_BT_UP)
        end_pairing(saved(bt.addr) ? PLAT_BT_WAITING : PLAT_BT_NONE);
    cyw43_arch_lwip_end();
}

int plat_bt_forget(void)
{
    if (!bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    if (bt.state == PLAT_BT_UP)
        hid_host_disconnect(bt.cid);
    hidkeys_release();
    bd_addr_t who;
    for (int i = 0; i < NVM_NUM_LINK_KEYS && saved(who); i++)
        gap_drop_link_key_for_bd_addr(who); /* the headphones stay */
    bt.name[0] = '\0';
    end_pairing(PLAT_BT_NONE);
    cyw43_arch_lwip_end();
    return PLAT_OK;
}

int plat_bt_sound_state(char *name, size_t n)
{
    struct headphones h;
    if (!bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    int state = pairing.state, have = headphones(&h);
    if (state == PLAT_BT_NONE && have)
        state = PLAT_BT_WAITING;
    snprintf(name, n, "%s", state >= PLAT_BT_JOINING ? pairing.new.name : have ? h.name : "");
    cyw43_arch_lwip_end();
    return state;
}

int plat_bt_sound_pair(void)
{
    sound_stop(); /* what an app left connected */
    if (!bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    pairing.found = 0;
    pairing.state = PLAT_BT_LOOKING;
    pairing.want = 1;
    go();
    cyw43_arch_lwip_end();
    return PLAT_OK;
}

void plat_bt_sound_stop(void)
{
    cyw43_arch_lwip_begin();
    if (pairing.state == PLAT_BT_LOOKING)
        gap_inquiry_stop();
    pairing.want = 0;
    pairing.state = PLAT_BT_NONE; /* a pairing under way ends by itself and is not kept */
    gap_set_bondable_mode(0);
    cyw43_arch_lwip_end();
}

int plat_bt_sound_forget(void)
{
    sound_stop();
    const btstack_tlv_t *tlv;
    void *context;
    struct headphones h;
    if (!bt_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    btstack_tlv_get_instance(&tlv, &context);
    if (headphones(&h)) {
        gap_drop_link_key_for_bd_addr(h.addr);
        tlv->delete_tag(context, SOUND_TAG);
    }
    cyw43_arch_lwip_end();
    return PLAT_OK;
}
