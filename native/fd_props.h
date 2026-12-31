/* Guest property table. SPDX-License-Identifier: Apache-2.0 */
#ifndef FLYDROID_FD_PROPS_H
#define FLYDROID_FD_PROPS_H

typedef struct fd_prop {
    char name[96];
    char value[384];
} fd_prop;

int fd_props_load(const char *root);
const char *fd_props_get(const char *name);
const fd_prop *fd_props_find(const char *name);
int fd_props_set(const char *name, const char *value);
int fd_props_count(void);
int fd_props_serve(const char *root);

#endif
