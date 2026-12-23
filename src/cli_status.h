#ifndef CTRON_CLI_STATUS_H
#define CTRON_CLI_STATUS_H

#include <stdbool.h>
#include "hw.h"

#ifndef CTRON_VERSION
#define CTRON_VERSION "dev"
#endif

int cmd_status(hw_state_t *hw);
int cmd_status_json(const hw_state_t *hw);
int cmd_doctor(hw_state_t *hw, bool as_json);
int cmd_watch(hw_state_t *hw);
int cmd_csv(hw_state_t *hw, const char *path);

#endif /* CTRON_CLI_STATUS_H */
