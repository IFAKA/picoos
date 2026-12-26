/* Sizes for BTstack (the SDK's Bluetooth library): one Classic keyboard and one pair of headphones. */
#pragma once
#define ENABLE_PRINTF_HEXDUMP /* the SDK does not compile without it */
#define HCI_OUTGOING_PRE_BUFFER_SIZE 4
#define MAX_NR_HCI_CONNECTIONS 2  /* keyboard and headphones */
#ifdef BT_SMALL /* the player: hardly any RAM left */
#define HCI_ACL_PAYLOAD_SIZE 1024
#define MAX_NR_HID_HOST_CONNECTIONS 1
#define MAX_NR_L2CAP_CHANNELS 8 /* keys 2, sound 2, service questions both ways */
#define MAX_NR_L2CAP_SERVICES 4
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 1
#define MAX_NR_AVDTP_CONNECTIONS 1
#else
#define HCI_ACL_PAYLOAD_SIZE (1691+4)
#define MAX_NR_HID_HOST_CONNECTIONS 2
#define MAX_NR_L2CAP_CHANNELS 8 /* keys 2, sound 2, service questions both ways */
#define MAX_NR_L2CAP_SERVICES 4
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 1
#define MAX_NR_AVDTP_CONNECTIONS 1
#endif
#define HCI_ACL_CHUNK_SIZE_ALIGNMENT 4
#define MAX_NR_SERVICE_RECORD_ITEMS 1
#define SDP_RESPONSE_BUFFER_SIZE 256 /* what we say about ourselves is under 200 bytes */
#define MAX_NR_BTSTACK_LINK_KEY_DB_MEMORY_ENTRIES 2
#define MAX_NR_CONTROLLER_ACL_BUFFERS 3
#define MAX_NR_CONTROLLER_SCO_PACKETS 3
#define ENABLE_HCI_CONTROLLER_TO_HOST_FLOW_CONTROL
#define HCI_HOST_ACL_PACKET_LEN 1024
#define HCI_HOST_ACL_PACKET_NUM 3
#define HCI_HOST_SCO_PACKET_LEN 120
#define HCI_HOST_SCO_PACKET_NUM 3
#define NVM_NUM_LINK_KEYS 4 /* keyboard, headphones, and the ones that replace them */
#define NVM_NUM_DEVICE_DB_ENTRIES 2
#define HAVE_EMBEDDED_TIME_MS
#define HAVE_ASSERT
#define HCI_RESET_RESEND_TIMEOUT_MS 1000
