#ifndef PIT417_CONTROL_STORE_H
#define PIT417_CONTROL_STORE_H

#include "edfiles.h"

enum { CONTROL_NODE_SIZE = 11 + (PIT417_NODE_MAX + 1) * 14 };

enum control_reset { CONTROL_RESET_GAME, CONTROL_RESET_NODES, CONTROL_RESET_IMMORTALS };

bool control_read_nodes(char nodes[CONTROL_NODE_SIZE]);
bool control_save_nodes(const char nodes[CONTROL_NODE_SIZE], const char original[CONTROL_NODE_SIZE]);
bool control_read_config(const char *name, char config[PIT_EDITOR_CONFIG_SIZE]);
bool control_save_config(const char *name, char config[PIT_EDITOR_CONFIG_SIZE], bool replace,
    const char *original);
bool control_delete_config(const char *name);
bool control_reset_data(enum control_reset operation);

#endif
