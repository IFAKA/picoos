/* The Wi-Fi chip's firmware, the one with Bluetooth (232 KB), at a fixed place, 0x100C0000 (CMakeLists.txt), kept apart from the program so that
 * `update` never writes it. */
#undef CYW43_RESOURCE_ATTRIBUTE
#define CYW43_RESOURCE_ATTRIBUTE __attribute__((aligned(4), section(".wifi_fw")))
#include "wb43439A0_7_95_49_00_combined.h"
_Static_assert(CYW43_WIFI_FW_LEN == 231077 && CYW43_CLM_LEN == 984, "update.c and report.py know these sizes");
