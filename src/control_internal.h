#ifndef CTRON_CONTROL_INTERNAL_H
#define CTRON_CONTROL_INTERNAL_H

#include <stdbool.h>
#include "control.h"

#define NB_WMI "/sys/devices/platform/asus-nb-wmi"
#define ARMOURY_ATTR "/sys/class/firmware-attributes/asus-armoury/attributes"

int  ctrl_nbwmi_write(const char *attr, int v);
bool ctrl_use_asusctl_first(void);
int  ctrl_active_profile_read(void);
int  ctrl_asusctl_exec_ok(const char *const argv[]);

#endif /* CTRON_CONTROL_INTERNAL_H */
