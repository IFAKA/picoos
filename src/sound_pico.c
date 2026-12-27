/* sound.h on the radio: an A2DP source (BTstack) that sends the ring of sound.c to the headphones `bt sound` paired.
 * BTstack moves from cyw43's interrupt; calls from the program take the lwIP lock. * AVRCP only to set the headphones' volume (`-` / `=`); no volume or play keys from them. */
#include <stdio.h>

#include "btstack.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "bt_pico.h"
#include "plat.h"
#include "sbcring.h"
#include "sound.h"

#define CONNECT_MS 15000
#define CALL_MS 2000                  /* headphones that called and set nothing up: we do */
#define CALLS 3                       /* headphones that were just let go often miss the first call */
#define AGAIN_MS 1000
#define PACKET (1 + 5 * SBC_FRAME_MAX) /* fits the usual 672 byte MTU */

static struct {
    int added, state, want;
    int calls, urgent;
    int asked_stream, open, streaming, asked_start, asked_send;
    uint16_t cid;                  /* 0: no signalling link */
    uint8_t seid;
    bd_addr_t addr;
    char name[32];
    uint32_t since;
    int bitpool;                   /* as the headphones asked, 0: not yet */
    uint32_t told, packets, failed; /* the report on USB: when, and what went out since */
    void *mem;
    uint16_t avrcp;                /* 0: no volume link */
    int volume_sent;               /* percent last asked of the headphones, -1: none */
} snd;
static uint8_t codec[4];
static struct out {
    uint8_t packet[PACKET];
} *out; /* the end of the memory sound_start() was given */
static uint8_t record[150]; /* BTstack keeps the pointer: it must outlive the memory an app lends */
static uint8_t volume_record[150];

static const uint8_t capabilities[] = {
    AVDTP_SBC_44100 << 4 | AVDTP_SBC_JOINT_STEREO,
    AVDTP_SBC_BLOCK_LENGTH_16 << 4 | AVDTP_SBC_SUBBANDS_8 << 2 | AVDTP_SBC_ALLOCATION_METHOD_LOUDNESS,
    2, SBC_BITPOOL
};

/* MEASURING `bt aac on`: AAC-LC (MPEG-2 and MPEG-4), 44.1 kHz, stereo, variable rate up to 320 kbit/s */
static const uint8_t aac_capabilities[] = { 0xC0, 0x01, 0x04, 0x84, 0xE2, 0x00 };
static uint8_t aac_codec[6], aac_seid;

/* Broadcom's own command (handle, 0xFF high or 0 normal). Without it Wi-Fi held the sound back 50-200 ms every second. */
static const hci_cmd_t acl_priority = { 0xFC57, "H1" };

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

static void lost(const char *why, int status)
{
    printf("sound: %s (0x%02x)\n", why, status);
    if (snd.cid)
        a2dp_source_disconnect(snd.cid); /* so that the next sound_start() can call again */
    snd.state = SOUND_GONE;
    snd.cid = 0;
    snd.open = snd.streaming = snd.asked_start = snd.asked_send = snd.asked_stream = snd.urgent = 0;
    ring_rest();
}

/* Starts or suspends the stream to match what sound_play() asked for. */
static void follow(void)
{
    if (!snd.open || snd.asked_start || snd.want == snd.streaming)
        return;
    uint8_t status = snd.want ? a2dp_source_start_stream(snd.cid, snd.seid) : a2dp_source_pause_stream(snd.cid, snd.seid);
    if (status == ERROR_CODE_SUCCESS)
        snd.asked_start = 1; /* one at a time; a busy link is asked again at the next poll */
}

static int payload(void)
{
    int max = a2dp_max_media_payload_size(snd.cid, snd.seid);
    return max > PACKET ? PACKET : max;
}

static void ask(void)
{
    if (snd.asked_send || !snd.streaming || !snd.want || !ring_due(time_us_32(), payload()))
        return;
    snd.asked_send = 1;
    a2dp_source_stream_endpoint_request_can_send_now(snd.cid, snd.seid);
}

static void send(void)
{
    uint32_t stamp;
    snd.asked_send = 0;
    if (!snd.streaming || !snd.want)
        return;
    int marker;
    int n = ring_packet(out->packet, payload(), &stamp, &marker);
    if (n) {
        if (a2dp_source_stream_send_media_payload_rtp(snd.cid, snd.seid, (uint8_t)marker, stamp, out->packet, (uint16_t)n) == ERROR_CODE_SUCCESS)
            snd.packets++;
        else
            snd.failed++;
    }
    ask(); /* more is due after a gap */
}

static void on_a2dp(uint8_t type, uint16_t channel, uint8_t *e, uint16_t size)
{
    bd_addr_t who;
    uint8_t status;
    (void)channel;
    (void)size;
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(e) != HCI_EVENT_A2DP_META)
        return;
    switch (hci_event_a2dp_meta_get_subevent_code(e)) {
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_ESTABLISHED:
        status = a2dp_subevent_signaling_connection_established_get_status(e);
        a2dp_subevent_signaling_connection_established_get_bd_addr(e, who);
        if (status != ERROR_CODE_SUCCESS) {
            printf("sound: no answer (0x%02x)\n", status); /* "no stream" follows */
            if (snd.state == SOUND_LOOKING)
                snd.cid = 0;
        } else if (bd_addr_cmp(who, snd.addr) || !snd.mem) {
            a2dp_source_disconnect(a2dp_subevent_signaling_connection_established_get_a2dp_cid(e)); /* not ours */
        } else {
            snd.cid = a2dp_subevent_signaling_connection_established_get_a2dp_cid(e);
            snd.state = SOUND_LOOKING;
            snd.since = now_ms();
            printf("sound: %s answers\n", snd.name);
        }
        break;
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_SBC_CONFIGURATION:
        status = a2dp_subevent_signaling_media_codec_sbc_configuration_get_max_bitpool_value(e);
        ring_bitpool(status);
        snd.bitpool = status;
        printf("sound: bitpool %d\n", status);
        if (ring_is_aac()) {
            ring_no_aac();
            lost("they offer no AAC: calling again without it", 0);
        }
        break;
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CAPABILITY: {
        uint8_t types = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_object_type_bitmap(e);
        uint32_t rate = a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_bit_rate(e);
        printf("sound: they take AAC: types 0x%02x, rates 0x%04x, channels 0x%02x, %lu bit/s\n", types,
               a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_sampling_frequency_bitmap(e),
               a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_channels_bitmap(e), (unsigned long)rate);
        if (!ring_is_aac() || !(types & 0xC0))
            break;
        avdtp_configuration_mpeg_aac_t want = { types & 0x80 ? AVDTP_AAC_MPEG2_LC : AVDTP_AAC_MPEG4_LC, 44100, 2,
            rate && rate < 320000 ? rate : 320000, a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_vbr(e), false };
        status = a2dp_source_set_config_mpeg_aac(a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_a2dp_cid(e),
            aac_seid, a2dp_subevent_signaling_media_codec_mpeg_aac_capability_get_remote_seid(e), &want);
        printf("sound: asked for AAC (0x%02x)\n", status);
        break;
    }
    case A2DP_SUBEVENT_SIGNALING_MEDIA_CODEC_MPEG_AAC_CONFIGURATION:
        printf("sound: they agreed to AAC\n");
        break;
    case A2DP_SUBEVENT_STREAM_ESTABLISHED:
        status = a2dp_subevent_stream_established_get_status(e);
        if (status != ERROR_CODE_SUCCESS) {
            if (snd.state == SOUND_LOOKING && !snd.cid && snd.calls < CALLS)
                snd.asked_stream = 0, snd.since = now_ms(); /* step() calls again */
            else
                lost("no stream", status);
            break;
        }
        snd.seid = a2dp_subevent_stream_established_get_local_seid(e);
        snd.open = 1;
        snd.state = SOUND_READY;
        printf("sound: ready, %d bytes a packet\n", payload());
        follow();
        if (!snd.avrcp) {
            uint16_t cid;
            status = avrcp_connect(snd.addr, &cid); /* refused if they called first: then we have it */
            printf("sound: volume link asked (0x%02x)\n", status); /* MEASURING */
        }
        break;
    case A2DP_SUBEVENT_STREAM_STARTED:
        snd.streaming = 1;
        snd.asked_start = 0;
        follow();
        break;
    case A2DP_SUBEVENT_STREAM_SUSPENDED:
        snd.streaming = snd.asked_start = snd.asked_send = 0;
        ring_rest();
        follow();
        break;
    case A2DP_SUBEVENT_COMMAND_REJECTED:
        /* after a refusal BTstack never again says that a stream started: only a new connection does */
        if (snd.open)
            lost("refused", 0);
        else
            printf("sound: command refused\n");
        break;
    case A2DP_SUBEVENT_STREAMING_CAN_SEND_MEDIA_PACKET_NOW:
        send();
        break;
    case A2DP_SUBEVENT_STREAM_RELEASED:
        if (snd.open)
            lost("went away", 0);
        break;
    case A2DP_SUBEVENT_SIGNALING_CONNECTION_RELEASED:
        if (snd.cid && a2dp_subevent_signaling_connection_released_get_a2dp_cid(e) == snd.cid) {
            snd.cid = 0;
            lost("went away", 0);
        }
        break;
    default:
        break;
    }
}

static void on_avrcp(uint8_t type, uint16_t channel, uint8_t *e, uint16_t size)
{
    bd_addr_t who;
    (void)channel;
    (void)size;
    if (type != HCI_EVENT_PACKET || hci_event_packet_get_type(e) != HCI_EVENT_AVRCP_META)
        return;
    switch (hci_event_avrcp_meta_get_subevent_code(e)) {
    case AVRCP_SUBEVENT_CONNECTION_ESTABLISHED:
        avrcp_subevent_connection_established_get_bd_addr(e, who);
        printf("sound: volume link (0x%02x)\n", avrcp_subevent_connection_established_get_status(e)); /* MEASURING */
        if (avrcp_subevent_connection_established_get_status(e) == ERROR_CODE_SUCCESS && !bd_addr_cmp(who, snd.addr)) {
            snd.avrcp = avrcp_subevent_connection_established_get_avrcp_cid(e);
            snd.volume_sent = -1;
        }
        break;
    case AVRCP_SUBEVENT_CONNECTION_RELEASED:
        if (avrcp_subevent_connection_released_get_avrcp_cid(e) == snd.avrcp) {
            snd.avrcp = 0;
            ring_absolute(0);
        }
        break;
    case AVRCP_SUBEVENT_SET_ABSOLUTE_VOLUME_RESPONSE: {
        int ok = avrcp_subevent_set_absolute_volume_response_get_command_type(e) == AVRCP_CTYPE_RESPONSE_ACCEPTED;
        ring_absolute(ok);
        printf("sound: volume %d %s\n", snd.volume_sent, ok ? "taken" : "refused");
        break;
    }
    default:
        break;
    }
}

/* Asks the headphones for the volume sound_volume() gave; a busy link is asked again at the next poll. */
static void volume(void)
{
    int p = ring_percent();
    if (!snd.avrcp || p == snd.volume_sent)
        return;
    uint8_t status = avrcp_controller_set_absolute_volume(snd.avrcp, (uint8_t)(p * 127 / 100));
    printf("sound: volume %d sent (0x%02x)\n", p, status); /* MEASURING */
    if (status == ERROR_CODE_SUCCESS)
        snd.volume_sent = p;
}

static void add_service(void)
{
    a2dp_source_init();
    a2dp_source_register_packet_handler(on_a2dp);
    avdtp_stream_endpoint_t *end = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_SBC,
        capabilities, sizeof capabilities, codec, sizeof codec);
    if (end)
        snd.seid = avdtp_local_seid(end);
    end = a2dp_source_create_stream_endpoint(AVDTP_AUDIO, AVDTP_CODEC_MPEG_2_4_AAC,
        aac_capabilities, sizeof aac_capabilities, aac_codec, sizeof aac_codec);
    if (end)
        aac_seid = avdtp_local_seid(end);
    sdp_init();
    a2dp_source_create_sdp_record(record, sdp_create_service_record_handle(), AVDTP_SOURCE_FEATURE_MASK_PLAYER, NULL, NULL);
    sdp_register_service(record);
    avrcp_init();
    avrcp_register_packet_handler(on_avrcp);
    avrcp_controller_init();
    avrcp_controller_register_packet_handler(on_avrcp);
    avrcp_target_init(); /* BTstack opens both halves of the link: each needs a handler */
    avrcp_target_register_packet_handler(on_avrcp);
    avrcp_controller_create_sdp_record(volume_record, sdp_create_service_record_handle(),
        1 << AVRCP_CONTROLLER_SUPPORTED_FEATURE_CATEGORY_MONITOR_OR_AMPLIFIER, NULL, NULL);
    sdp_register_service(volume_record);
    gap_set_class_of_device(0x20041C); /* audio source: some headphones look before they call */
    gap_set_page_timeout(0x2000);      /* 5 s: one radio, Wi-Fi waits while we call */
    gap_set_allow_role_switch(false);  /* we lead both links, keyboard and sound */
    snd.added = 1;
}

/* Calls the headphones, CALLS times at most: then only sound_start() tries again. */
static void call(void)
{
    if (snd.asked_stream || hci_get_state() != HCI_STATE_WORKING)
        return;
    snd.asked_stream = 1;
    snd.calls++;
    snd.since = now_ms();
    uint16_t cid = 0;
    uint8_t status = a2dp_source_establish_stream(snd.addr, &cid);
    if (status != ERROR_CODE_SUCCESS)
        lost("cannot call", status);
    else if (cid)
        snd.cid = cid;
}

static void step(void)
{
    if (snd.state == SOUND_LOOKING) {
        if (!snd.cid && (!snd.calls || now_ms() - snd.since >= AGAIN_MS))
            call();
        else if (!snd.asked_stream && now_ms() - snd.since >= CALL_MS)
            call(); /* they called us and then waited */
        if (snd.state == SOUND_LOOKING && now_ms() - snd.since >= CONNECT_MS) {
            lost("too long", 0);
        }
    }
    hci_connection_t *link = snd.open && !snd.urgent ? hci_connection_for_bd_addr_and_type(snd.addr, BD_ADDR_TYPE_ACL) : NULL;
    if (link && hci_can_send_command_packet_now())
        snd.urgent = hci_send_cmd(&acl_priority, link->con_handle, 0xFF) == ERROR_CODE_SUCCESS;
    follow();
    ask();
    volume();
    if (snd.want && now_ms() - snd.told >= 5000) { /* for a silent test: what went to the headphones */
        snd.told = now_ms();
        printf("sound: %s, %u packets sent (%u failed), loudest %d of 32767, %u s played\n", snd.streaming ? "streaming" : "not streaming",
               (unsigned)snd.packets, (unsigned)snd.failed, ring_loudest(), (unsigned)(sound_played() / 44100));
        snd.packets = snd.failed = 0;
        extern unsigned net_count_in, net_count_drop, net_count_gap, net_count_most; /* MEASURING, plat_pico.c */
        printf("net: in %u dropped %u gap %u heap %u\n", net_count_in, net_count_drop, net_count_gap, net_count_most);
        net_count_in = net_count_drop = net_count_gap = net_count_most = 0;
    }
}

void sound_start(void *mem, int size)
{
    if (mem != snd.mem) { /* a second try keeps what waits */
        out = (struct out *)((uint8_t *)mem + size) - 1;
        ring_init(mem, size - (int)sizeof *out);
        if (snd.bitpool)
            ring_bitpool(snd.bitpool);
        snd.mem = mem;
    }
    if (snd.state == SOUND_LOOKING || snd.state == SOUND_READY)
        return;
    /* what is saved can be read as soon as the Wi-Fi chip is up: with no headphones, Bluetooth stays off */
    if (pico_radio_on()) {
        cyw43_arch_lwip_begin();
        int saved = bt_sound_saved(snd.addr, snd.name);
        cyw43_arch_lwip_end();
        if (!saved) {
            snd.state = SOUND_NONE;
            return;
        }
    }
    if (!bt_on()) {
        snd.state = SOUND_GONE;
        printf("sound: the radio did not start\n");
        return;
    }
    cyw43_arch_lwip_begin();
    if (!snd.added)
        add_service();
    snd.state = SOUND_LOOKING;
    snd.asked_stream = snd.calls = 0;
    snd.since = now_ms();
    printf("sound: calling %s\n", snd.name);
    step();
    cyw43_arch_lwip_end();
}

int plat_bt_sound_aac(int on) /* MEASURING */
{
    ring_aac(on);
    return PLAT_OK;
}

int sound_state(void) { return snd.state; }

const char *sound_name(void) { return snd.name; }

void sound_play(int on)
{
    if (snd.want == on)
        return;
    snd.want = on;
    cyw43_arch_lwip_begin();
    if (!on)
        ring_rest();
    follow();
    cyw43_arch_lwip_end();
}

void sound_poll(void)
{
    cyw43_arch_lwip_begin();
    step();
    cyw43_arch_lwip_end();
}

void sound_stop(void)
{
    if (snd.avrcp) {
        cyw43_arch_lwip_begin();
        avrcp_disconnect(snd.avrcp);
        cyw43_arch_lwip_end();
    }
    if (snd.cid) {
        cyw43_arch_lwip_begin();
        a2dp_source_disconnect(snd.cid);
        cyw43_arch_lwip_end();
        for (int i = 0; i < 50 && snd.cid; i++)
            busy_wait_ms(10);
    }
    snd.cid = 0;
    snd.open = snd.streaming = snd.asked_start = snd.asked_send = snd.asked_stream = snd.urgent = snd.want = 0;
    snd.state = SOUND_NONE;
    snd.mem = NULL;
}
