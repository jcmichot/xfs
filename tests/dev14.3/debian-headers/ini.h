/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal ABI declarations for the Debian 13 runtime libraries only.
 * Use distribution development headers on normal build hosts. */
#ifndef LOCAL_INI_COMPAT_H
#define LOCAL_INI_COMPAT_H
typedef int (*ini_handler)(void *,const char *,const char *,const char *);
int ini_parse(const char *,ini_handler,void *);
#endif
