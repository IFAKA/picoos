/* The Wi-Fi chip's firmware, the one with Bluetooth (232 KB), at a fixed place, 0x100C0000 (CMakeLists.txt), so the player
 * and the browser use this one copy (their own wifi_fw.h has its address and sizes: change them there when a new SDK brings
 * another firmware). */
#undef CYW43_RESOURCE_ATTRIBUTE
#define CYW43_RESOURCE_ATTRIBUTE __attribute__((aligned(4), section(".wifi_fw")))
#include "wb43439A0_7_95_49_00_combined.h"
_Static_assert(CYW43_WIFI_FW_LEN == 231077 && CYW43_CLM_LEN == 984, "tell the player and the browser");
