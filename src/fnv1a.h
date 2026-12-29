/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/*
 * fnv1a.h — the ONE 64-bit FNV-1a hash used for inode numbers, shared
 * by the httpfs transport (util.c, netfs.c) and the parser chain
 * (parserfs.c).  static inline: every translation unit gets its
 * own copy, so no link-time coordination is needed.
 */
#ifndef HTTPFS_FNV1A_H
#define HTTPFS_FNV1A_H

#include <stdint.h>

static inline uint64_t
fnv1a (const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *) s; *p != '\0'; p++)
      {
        h ^= (uint64_t) *p;
        h *= 1099511628211ULL;
      }
    return h;
}

#endif /* HTTPFS_FNV1A_H */
