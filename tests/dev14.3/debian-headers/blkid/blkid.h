/* SPDX-License-Identifier: BSD-2-Clause
 * Minimal ABI declarations for the Debian 13 runtime libraries only.
 * Use distribution development headers on normal build hosts. */
#ifndef LOCAL_BLKID_COMPAT_H
#define LOCAL_BLKID_COMPAT_H
#include <stddef.h>
typedef struct blkid_struct_probe *blkid_probe;
typedef struct blkid_struct_topology *blkid_topology;
blkid_probe blkid_new_probe_from_filename(const char *);
int blkid_probe_enable_partitions(blkid_probe,int);
int blkid_do_fullprobe(blkid_probe);
int blkid_probe_lookup_value(blkid_probe,const char *,const char **,size_t *);
void blkid_free_probe(blkid_probe);
blkid_topology blkid_probe_get_topology(blkid_probe);
unsigned long blkid_topology_get_logical_sector_size(blkid_topology);
unsigned long blkid_topology_get_physical_sector_size(blkid_topology);
unsigned long blkid_topology_get_minimum_io_size(blkid_topology);
unsigned long blkid_topology_get_optimal_io_size(blkid_topology);
unsigned long blkid_topology_get_alignment_offset(blkid_topology);
#endif
