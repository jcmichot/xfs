/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal ABI declarations for the Debian 13 runtime libraries only.
 * Use distribution development headers on normal build hosts. */
#ifndef LOCAL_UUID_COMPAT_H
#define LOCAL_UUID_COMPAT_H
typedef unsigned char uuid_t[16];
int uuid_compare(const uuid_t, const uuid_t);
void uuid_unparse(const uuid_t, char *);
int uuid_parse(const char *, uuid_t);
int uuid_is_null(const uuid_t);
void uuid_generate(uuid_t);
void uuid_clear(uuid_t);
void uuid_copy(uuid_t, const uuid_t);
#endif
