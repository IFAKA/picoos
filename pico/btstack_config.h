/* Sizes for BTstack (the SDK's Bluetooth library): one Classic keyboard and one pair of headphones (sound, microphone). */
#pragma once
#define ENABLE_PRINTF_HEXDUMP /* the SDK does not compile without it */
#define ENABLE_SCO_OVER_HCI
#define ENABLE_HFP_WIDE_BAND_SPEECH
#define HCI_OUTGOING_PRE_BUFFER_SIZE 4
/* What has no MAX_NR_ here comes from the heap, only while it is there: a connection (1.2 KB each; keyboard, headphones and, during `talk`,
 * their microphone, which counts as one more; may_connect() turns others away) and the call itself (HFP, RFCOMM). */
#define HAVE_MALLOC
#define HCI_ACL_PAYLOAD_SIZE (1021+4) /* the longest packet on the air; four buffers of this size */
#define MAX_NR_HID_HOST_CONNECTIONS 2
#define MAX_NR_L2CAP_CHANNELS 8 /* keys 2, sound 2, service questions both ways */
#define MAX_NR_L2CAP_SERVICES 5
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 1
#define MAX_NR_AVDTP_CONNECTIONS 1
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT 4
#define MAX_NR_SERVICE_RECORD_ITEMS 2
#define SDP_RESPONSE_BUFFER_SIZE 256 /* what we say about ourselves is under 200 bytes */
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 2
#define MAX_NR_CONTROLLER_ACL_BUFFERS 3
#define MAX_NR_CONTROLLER_SCO_PACKETS 3
/* no ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL: the microphone was only tried without */
#define HCI_HOST_ACL_PACKET_LEN 1024
#define HCI_HOST_ACL_PACKET_NUM 3
#define HCI_HOST_SCO_PACKET_LEN 120
#define HCI_HOST_SCO_PACKET_NUM 3
#define NVM_NUM_LINK_KEYS 4 /* keyboard, headphones, and the ones that replace them */
#define NVM_NUM_DEVICE_DB_ENTRIES 2
#define HAVE_EMBEDDED_TIME_MS
#define HAVE_ASSERT
#define HCI_RESET_RESEND_TIMEOUT_MS 1000
