/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* api-main.c — verification build of gnuai-api-translator on non-Hurd
 * hosts: reads ONE HTTP request from stdin (or --in FILE), writes the
 * HTTP response to stdout.  Lets the test suite drive the translator
 * front-end logic without settrans. */

#include "api-core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

char api_orch_node[512] = "/orchestrate";
char api_db_node[512] = "/db";

static void
usage (FILE *out, const char *prog)
{
  fprintf (out,
           "Usage: %s [--orchestrate PATH] [--db PATH] [--in FILE]\n"
           "  reads one HTTP request on stdin, writes the response on stdout\n"
           "  -h, --help     display this help and exit\n"
           "  -V, --version  output version information and exit\n", prog);
}

int
main (int argc, char *argv[])
{
  const char *infile = NULL;

  for (int i = 1; i < argc; i++)
    {
      if (strcmp (argv[i], "--version") == 0 || strcmp (argv[i], "-V") == 0)
        {
          printf ("gnuai-api-translator (GNU AI httpfs-translator) 0.1.2"
                  " — GPLv3+\n");
          return 0;
        }
      if (strcmp (argv[i], "--help") == 0 || strcmp (argv[i], "-h") == 0)
        {
          usage (stdout, argv[0]);
          return 0;
        }
      if (strcmp (argv[i], "--orchestrate") == 0 && i + 1 < argc)
        {
          if (strlen (argv[i + 1]) >= sizeof api_orch_node)
            return 2;
          strcpy (api_orch_node, argv[++i]);
        }
      else if (strcmp (argv[i], "--db") == 0 && i + 1 < argc)
        {
          if (strlen (argv[i + 1]) >= sizeof api_db_node)
            return 2;
          strcpy (api_db_node, argv[++i]);
        }
      else if (strcmp (argv[i], "--in") == 0 && i + 1 < argc)
        infile = argv[++i];
      else
        {
          fprintf (stderr, "%s: unknown option: %s\n", argv[0], argv[i]);
          usage (stderr, argv[0]);
          return 2;
        }
    }

  static char req[API_REQ_MAX];
  static char resp[API_REQ_MAX + 512];
  size_t used = 0;

  if (infile != NULL)
    {
      FILE *f = fopen (infile, "rb");
      if (f == NULL)
        return 1;
      used = fread (req, 1, sizeof req - 1, f);
      fclose (f);
    }
  else
    {
      ssize_t n;
      while (used < sizeof req - 1
             && (n = read (STDIN_FILENO, req + used, sizeof req - 1 - used)) > 0)
        used += (size_t) n;
    }
  req[used] = '\0';

  char method[16], path[512];
  const char *body;
  size_t body_len;
  size_t rlen = 0;

  int prc = used > 0
      ? api_parse_request (req, used, method, sizeof method,
                           path, sizeof path, &body, &body_len) : -1;

  if (prc == 0)
    rlen = api_handle (method, path, body, body_len,
                       api_orch_node, api_db_node, resp, sizeof resp);
  if (rlen == 0)
    {
      static const char bad[] =
          "HTTP/1.1 400 Bad Request\r\nContent-Length: 2\r\n"
          "Connection: close\r\n\r\n{}";
      static const char r413[] =
          "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 2\r\n"
          "Connection: close\r\n\r\n{}";
      const char *msg = prc == -2 ? r413 : bad;
      size_t ml = prc == -2 ? sizeof r413 - 1 : sizeof bad - 1;

      memcpy (resp, msg, ml);
      rlen = ml;
    }
  fwrite (resp, 1, rlen, stdout);
  return 0;
}
