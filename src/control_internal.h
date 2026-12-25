#ifndef CTRON_CONTROL_INTERNAL_H
#define CTRON_CONTROL_INTERNAL_H

#include <stdbool.h>
#include "control.h"

#define NB_WMI "/sys/devices/platform/asus-nb-wmi"
#define ARMOURY_ATTR "/sys/class/firmware-attributes/asus-armoury/attributes"
/* asusd can stall ~6 s on Bluetooth HIDP GET_REPORT timeouts (e.g. an Xbox
 * controller connected during gaming) before handling a D-Bus write call;
 * 10 s lets legitimate writes land while still bounding wedged daemons. */
#define CTRL_ASUSCTL_TIMEOUT_S 10

int  ctrl_nbwmi_write(const char *attr, int v);
bool ctrl_use_asusctl_first(void);
int  ctrl_active_profile_read(void);
int  ctrl_asusctl_exec_ex(const char *const argv[], int timeout_s,
                          char *why, size_t why_n);
int  ctrl_asusctl_exec_ok(const char *const argv[]);

#endif /* CTRON_CONTROL_INTERNAL_H */
