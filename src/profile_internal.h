#ifndef CTRON_PROFILE_INTERNAL_H
#define CTRON_PROFILE_INTERNAL_H

#include <stddef.h>
#include "profile.h"

void prof_seed_rng(void);
void prof_mkdir_parent(const char *path);
void prof_cleanup_empty_group_dir(const char *ctr_path);
void prof_path(const char *name, char *out, size_t n);
void prof_list_from_glob(char list[][PROFILE_NAME_MAX], int *count, int max,
                         const char *pattern, size_t dirlen);
int  prof_name_cmp(const void *a, const void *b);
int  prof_asusd_value(const char *val);
int  prof_eff_mhz_for_cpu(const hw_state_t *hw, int cpu_id, int req);

#endif /* CTRON_PROFILE_INTERNAL_H */
