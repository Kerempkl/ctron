#ifndef CTRON_HW_INTERNAL_H
#define CTRON_HW_INTERNAL_H

#include "hw.h"

/* Full per-CPU static column sweep cadence during fast polls (ms). */
#define HW_SWEEP_STATIC_MS 5000

/* Cached sysfs hwmon/power_supply path lookups (hw.c). */
int hw_cached_hwmon(char *cache, const char *want, char *out, size_t n);
int hw_cached_hwmon_nth(char *cache, const char *want, int nth,
                        char *out, size_t n);
int hw_cached_supply(char *cache, const char *type, char *out, size_t n);

/* Fan curve hwmon refresh respecting hw->fan_staged (hw.c). */
void hw_fan_hwmon_read(hw_state_t *hw);

/* Per-CPU scaling_max (+ optional full static column) sweep (hw.c). */
void hw_cpu_limits_sweep(hw_state_t *hw, bool full);

/* Rootless ryzen_smu PM table reader for per-core temps/power/volt/limits (hw_sensors.c). */
void hw_read_ryzen_smu_core_temps(hw_state_t *hw);

/* Rootless intel-rapl energy_uj delta watt reader with EACCES latch (hw_sensors.c). */
void hw_read_intel_rapl_energy(hw_state_t *hw);

/* One-shot probe of SupportedBasicModes over D-Bus during hw_init (hw_asusd.c). */
void hw_aura_probe_modes(hw_state_t *hw);

/* ASUS charger mode reader (asus-armoury/charge_mode -> asus-nb-wmi/charge_mode). */
int hw_read_charge_mode(void);

#endif /* CTRON_HW_INTERNAL_H */
