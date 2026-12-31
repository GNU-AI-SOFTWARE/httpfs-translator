/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* api-core.h — shared core of gnuai-api: HTTP request parsing and
 * routing onto the /orchestrate and /db translator nodes.  Used by
 * the TCP server (gnuai-api, any POSIX host) and by the Hurd
 * translator (gnuai-api-translator, node /api). */

#ifndef GNUAI_API_CORE_H
#define GNUAI_API_CORE_H

#include <stddef.h>

#define API_REQ_MAX (1u << 20)      /* 1 MiB request cap, like the nodes */

/* Parse one HTTP request from REQ[0..len): request line
 * "METHOD PATH HTTP/x" then headers then body.  METHOD/PATH are
 * NUL-terminated copies; *BODY/*BODY_LEN point into REQ (not copied).
 * Returns 0 on success, -1 on malformed request, -2 when the declared
 * body exceeds API_REQ_MAX, -3 when the request is merely incomplete
 * (more bytes may still arrive — do not answer 400 yet). */
int api_parse_request (const char *req, size_t len,
                       char *method, size_t method_cap,
                       char *path, size_t path_cap,
                       const char **body, size_t *body_len);

/* Build the canned error response for a failed api_parse_request:
   PRC -1 -> 400, -2 -> 413 (same bytes on every front-end).
   Returns the response length, 0 if it does not fit in OUT. */
size_t api_simple_error (int prc, char *out, size_t out_cap);

/* Handle one request and build the FULL HTTP response (status line,
 * headers, body) into OUT.  Returns the response length, 0 if it
 * does not fit.  ORCH_NODE/DB_NODE are the translator nodes to
 * forward to. */
size_t api_handle (const char *method, const char *path,
                   const char *body, size_t body_len,
                   const char *orch_node, const char *db_node,
                   char *out, size_t out_cap);

#endif /* GNUAI_API_CORE_H */
