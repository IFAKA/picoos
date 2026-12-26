/* The microphone of the headphones `bt sound` paired, for talk.c: a phone call (HFP) to them with BTstack, only while `talk` listens.
 * The radio chip's own Bluetooth firmware restarts when a call starts (pico-sdk issue 1461); pico/cyw43_btfw_43439.h is the repaired one.
 * Before and after a `talk` nothing here answers anyone. What sits in the memory talk.c gives is touched only in between. */
#include <stdio.h>
#include <string.h>

#include "btstack.h"
#include "pico/cyw43_arch.h"
#include "pico/stdlib.h"

#include "bt_pico.h"
#include "layout.h"
#include "plat.h"
#include "sound.h"

#define CALLS 3          /* headphones that were just let go often miss the first call */
#define CALL_AGAIN_MS 12000
#define OPENS 4
#define OPEN_AGAIN_MS 8000
#define CHANNEL 1
#define FRAME 60         /* bytes of one mSBC frame on the air: 7.5 ms, 120 samples */
#define PACKET_MAX 120
#define POLL_MS 2        /* the chip's signal alone is not enough: its 4 KB buffer filled up and it restarted */

struct packet {
    uint8_t bad, n, data[PACKET_MAX];
};
struct mic {
    const btstack_sbc_decoder_t *decoder;
    btstack_sbc_decoder_bluedroid_t sbc;
    int16_t pcm[2 * PACKET_MAX]; /* decoded, waiting for plat_mic_read */
    int pcm_n, pcm_at;
    int16_t last;                /* 8 kHz: the sample before */
    unsigned slots;
    struct packet ring[];
};
/* BTstack and the interrupt keep pointers to these, so they are not in the lent memory. */
static struct {
    struct mic *mem; /* NULL: closed, packets are dropped */
    volatile unsigned in, out;
    volatile int state, linked, audio, codec, again;
    int calls, opens, polling;
    unsigned sent, lost;
    uint32_t next;
    hci_con_handle_t acl, sco;
    uint32_t handle; /* of the service record */
    bd_addr_t addr;
} mic;
static uint8_t record[150];
static async_at_time_worker_t poll_worker;

static uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

/* An encoded frame without sound: headphones send only while they get something. */
static void silence(uint8_t *p, unsigned count)
{
    static const uint8_t number[] = { 0x08, 0x38, 0xC8, 0xF8 }, head[] = { 0xAD, 0, 0, 0xC5, 0, 0, 0, 0 },
                         body[] = { 0x77, 0x6D, 0xB6, 0xDD, 0xDB, 0x6D, 0xB7, 0x76, 0xDB, 0x6D, 0xDD, 0xB6, 0xDB };
    p[0] = 1;
    p[1] = number[count % 4];
    memcpy(p + 2, head, sizeof head);
    for (int i = 0; i < 49; i++)
        p[10 + i] = body[i % 13];
    p[58] = 0x6C;
    p[59] = 0;
}

static void send(void)
{
    if (!mic.mem || !mic.audio)
        return;
    int n = hci_get_sco_packet_length_for_connection(mic.sco) - 3;
    if (n <= 0 || n > PACKET_MAX)
        return;
    hci_reserve_packet_buffer();
    uint8_t *p = hci_get_outgoing_packet_buffer();
    little_endian_store_16(p, 0, mic.sco);
    p[2] = (uint8_t)n;
    memset(p + 3, 0, (size_t)n);
    if (mic.codec == HFP_CODEC_MSBC)
        for (int at = 0; at + FRAME <= n; at += FRAME)
            silence(p + 3 + at, mic.sent++);
    hci_send_sco_packet_buffer(n + 3);
    hci_request_sco_can_send_now_event();
}

static void on_event(uint8_t type, uint16_t channel, uint8_t *e, uint16_t size);

static void on_sound(uint8_t type, uint16_t channel, uint8_t *p, uint16_t size)
{
    if (type == HCI_EVENT_PACKET) { /* "you can send now" comes to this handler only */
        on_event(type, channel, p, size);
        return;
    }
    if (type != HCI_SCO_DATA_PACKET || size <= 3 || !mic.mem)
        return;
    if (mic.in - mic.out >= mic.mem->slots) {
        mic.lost++;
        return;
    }
    struct packet *k = &mic.mem->ring[mic.in % mic.mem->slots];
    k->bad = p[1] >> 4 & 3;
    k->n = (uint8_t)btstack_min(size - 3, PACKET_MAX);
    memcpy(k->data, p + 3, k->n);
    mic.in++;
}

static void on_event(uint8_t type, uint16_t channel, uint8_t *e, uint16_t size)
{
    int status;
    (void)channel;
    (void)size;
    if (type != HCI_EVENT_PACKET)
        return;
    if (hci_event_packet_get_type(e) == HCI_EVENT_SCO_CAN_SEND_NOW) {
        send();
        return;
    }
    if (hci_event_packet_get_type(e) != HCI_EVENT_HFP_META)
        return;
    switch (hci_event_hfp_meta_get_subevent_code(e)) {
    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_ESTABLISHED:
        status = hfp_subevent_service_level_connection_established_get_status(e);
        printf("mic: headphones 0x%02x\n", status);
        mic.linked = !status;
        mic.acl = hfp_subevent_service_level_connection_established_get_acl_handle(e);
        mic.next = now_ms() + (status ? 2500 : 300);
        if (mic.linked && !mic.mem) /* it answered after `talk` was stopped: let go, or the next one gets no answer */
            hfp_ag_release_service_level_connection(mic.acl);
        break;
    case HFP_SUBEVENT_SERVICE_LEVEL_CONNECTION_RELEASED:
        printf("mic: let go\n");
        mic.linked = mic.audio = 0;
        mic.next = now_ms() + 2500;
        break;
    case HFP_SUBEVENT_AUDIO_CONNECTION_ESTABLISHED:
        status = hfp_subevent_audio_connection_established_get_status(e);
        mic.codec = hfp_subevent_audio_connection_established_get_negotiated_codec(e);
        printf("mic: open 0x%02x, codec %d\n", status, mic.codec);
        mic.next = now_ms() + 1500;
        if (status)
            break;
        mic.sco = hfp_subevent_audio_connection_established_get_sco_handle(e);
        mic.audio = 1;
        hci_request_sco_can_send_now_event();
        break;
    case HFP_SUBEVENT_AUDIO_CONNECTION_RELEASED:
        printf("mic: closed\n");
        mic.audio = 0;
        mic.next = now_ms() + 1500;
        break;
    default:
        break;
    }
}

static void poll(async_context_t *context, async_at_time_worker_t *worker)
{
    if (!mic.polling)
        return;
    btstack_run_loop_poll_data_sources_from_irq();
    async_context_add_at_time_worker_in_ms(context, worker, POLL_MS);
}

/* Offered only while `talk` runs, or headphones that play music would open it by themselves. */
static void offer(void)
{
    static hfp_ag_indicator_t signs[] = { /* the usual seven, in the usual order: headphones ask for them */
        { 1, "service", 0, 1, 1, 0, 0, 0 }, { 2, "call", 0, 1, 0, 1, 1, 0 }, { 3, "callsetup", 0, 3, 0, 1, 1, 0 },
        { 4, "battchg", 0, 5, 3, 0, 0, 0 }, { 5, "signal", 0, 5, 5, 0, 1, 0 }, { 6, "roam", 0, 1, 0, 0, 1, 0 },
        { 7, "callheld", 0, 2, 0, 1, 1, 0 } };
    static const uint8_t codecs[] = { HFP_CODEC_CVSD, HFP_CODEC_MSBC };
    static btstack_packet_callback_registration_t events;
    const uint16_t can = 1u << HFP_AGSF_ESCO_S4 | 1u << HFP_AGSF_CODEC_NEGOTIATION;
    bt_services();
    hfp_ag_init(CHANNEL);
    hfp_ag_init_supported_features(can);
    hfp_ag_init_codecs(sizeof codecs, codecs);
    hfp_ag_init_ag_indicators(sizeof signs / sizeof signs[0], signs);
    hfp_set_sco_packet_types(SCO_PACKET_TYPES_EV3 | SCO_PACKET_TYPES_2EV3); /* what the repaired firmware knows */
    hci_set_sco_voice_setting(0x60);
    hfp_ag_register_packet_handler(on_event);
    hci_register_sco_packet_handler(on_sound);
    events.callback = on_event;
    hci_add_event_handler(&events); /* a second time does nothing */
    if (!mic.handle)
        mic.handle = sdp_create_service_record_handle();
    memset(record, 0, sizeof record);
    hfp_ag_create_sdp_record_with_codecs(record, mic.handle, CHANNEL, "picoos", 0, can, sizeof codecs, codecs);
    sdp_register_service(record);
    gap_set_class_of_device(0x20041C);
    gap_set_allow_role_switch(false); /* we lead both links, as in sound_pico.c */
}

/* One step towards sound: called often by talk.c. */
static void step(void)
{
    if (mic.audio || hci_get_state() != HCI_STATE_WORKING || (int32_t)(now_ms() - mic.next) < 0)
        return;
    if (!mic.linked) {
        if (mic.calls++ >= CALLS) {
            mic.state = PLAT_MIC_FAILED;
            return;
        }
        mic.next = now_ms() + CALL_AGAIN_MS;
        printf("mic: call %d 0x%02x\n", mic.calls, hfp_ag_establish_service_level_connection(mic.addr));
        return;
    }
    if (mic.opens++ >= OPENS) {
        mic.state = PLAT_MIC_FAILED;
        return;
    }
    mic.next = now_ms() + OPEN_AGAIN_MS;
    if (mic.opens == 1) { /* some open the microphone only in a call */
        hfp_ag_outgoing_call_initiated();
        hfp_ag_outgoing_call_established();
    }
    hfp_ag_establish_audio_connection(mic.acl);
}

static void decoded(int16_t *s, int n, int channels, int rate, void *context)
{
    struct mic *m = context;
    (void)channels;
    (void)rate;
    for (int i = 0; i < n && m->pcm_n < (int)(sizeof m->pcm / sizeof m->pcm[0]); i++)
        m->pcm[m->pcm_n++] = s[i];
}

/* ---- plat.h ---- */

int plat_mic_start(void *mem, size_t n)
{
    char name[32];
    sound_stop();
    if (!pico_radio_on())
        return PLAT_EIO;
    cyw43_arch_lwip_begin();
    int saved = bt_sound_saved(mic.addr, name);
    cyw43_arch_lwip_end();
    if (!saved)
        return PLAT_ENOENT;
    if (!bt_on())
        return PLAT_EIO;
    struct mic *m = mem;
    memset(m, 0, sizeof *m);
    m->slots = (unsigned)((n - sizeof *m) / sizeof m->ring[0]);
    m->decoder = btstack_sbc_decoder_bluedroid_init_instance(&m->sbc);
    m->decoder->configure(&m->sbc, SBC_MODE_mSBC, decoded, m);
    cyw43_arch_lwip_begin();
    mic.in = mic.out = mic.sent = mic.lost = 0;
    mic.calls = mic.opens = 0; /* a link from before may still be ending: on_event keeps that */
    mic.state = PLAT_MIC_CALLING;
    mic.next = now_ms();
    mic.mem = m;
    offer();
    mic.polling = 1;
    poll_worker.do_work = poll;
    async_context_add_at_time_worker_in_ms(cyw43_arch_async_context(), &poll_worker, POLL_MS);
    cyw43_arch_lwip_end();
    printf("mic: calling %s\n", name);
    return PLAT_OK;
}

int plat_mic_state(void)
{
    cyw43_arch_lwip_begin();
    if (mic.mem && mic.state != PLAT_MIC_FAILED)
        step();
    cyw43_arch_lwip_end();
    return mic.state;
}

int plat_mic_read(int16_t *s, int n)
{
    struct mic *m = mic.mem;
    int got = 0;
    while (m && got < n) {
        if (m->pcm_at < m->pcm_n) {
            s[got++] = m->pcm[m->pcm_at++];
            continue;
        }
        if (mic.in == mic.out)
            break;
        struct packet *k = &m->ring[mic.out % m->slots];
        m->pcm_at = m->pcm_n = 0;
        if (mic.codec == HFP_CODEC_MSBC) {
            m->decoder->decode_signed_16(&m->sbc, k->bad, k->data, k->n);
        } else { /* 8 kHz: the sample between two is their middle */
            for (int i = 0; i + 1 < k->n; i += 2) {
                int16_t now = (int16_t)little_endian_read_16(k->data, i);
                m->pcm[m->pcm_n++] = (int16_t)((m->last + now) / 2);
                m->pcm[m->pcm_n++] = m->last = now;
            }
        }
        if (!mic.out++)
            mic.state = PLAT_MIC_ON; /* sound comes, not only a link */
    }
    return got;
}

static void wait_for(volatile int *end)
{
    for (int i = 0; i < 100 && *end; i++)
        sleep_ms(10);
}

void plat_mic_stop(void)
{
    if (!mic.mem)
        return;
    printf("mic: %u packets, %u lost\n", mic.in, mic.lost);
    cyw43_arch_lwip_begin();
    if (mic.audio)
        hfp_ag_release_audio_connection(mic.acl);
    cyw43_arch_lwip_end();
    wait_for(&mic.audio);
    cyw43_arch_lwip_begin();
    if (mic.linked)
        hfp_ag_release_service_level_connection(mic.acl);
    cyw43_arch_lwip_end();
    wait_for(&mic.linked);
    cyw43_arch_lwip_begin();
    mic.mem = NULL;
    mic.polling = 0;
    async_context_remove_at_time_worker(cyw43_arch_async_context(), &poll_worker);
    sdp_unregister_service(mic.handle);
    rfcomm_unregister_service(CHANNEL);
    cyw43_arch_lwip_end();
    mic.state = PLAT_MIC_OFF;
}

/* The net stays in flash: voice.c reads each weight once. */
const uint8_t *plat_voice_net(void)
{
    const uint8_t *net = (const uint8_t *)(XIP_BASE + VOICE_AT);
    return net[0] == 0xFF ? NULL : net;
}
