/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* gnuai-api.c — phase E4: TCP front-end of the GNU AI HTTP/JSON API.
 * Pure POSIX sockets; runs on GNU/Hurd and any Linux host as an
 * ordinary process.  All routing lives in api-core.c, shared with the
 * Hurd translator front-end (gnuai-api-translator, node /api).
 *
 *   gnuai-api --port 8080 --orchestrate /orchestrate --db /db
 *
 * One request at a time (sequential accept loop), Connection: close.
 * The request body IS the command line written to the node; the node's
 * answer is returned verbatim (full HTTP response built by api-core).
 */

#include "api-core.h"

#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define DEFAULT_PORT "8080"   /* string: printed with %s in usage */

static const char *opt_port = DEFAULT_PORT;
static const char *opt_orch = "/orchestrate";
static const char *opt_db = "/db";

static void
usage (FILE *out, const char *prog)
{
  fprintf (out,
           "Usage: %s [--port N] [--orchestrate PATH] [--db PATH]\n"
           "  --port N           TCP port to listen on (default %s)\n"
           "  --orchestrate PATH /orchestrate node (default %s)\n"
           "  --db PATH          /db node (default %s)\n"
           "  -h, --help         display this help and exit\n"
           "  -V, --version      output version information and exit\n",
           prog, DEFAULT_PORT, "/orchestrate", "/db");
}

static void
send_all (int fd, const char *buf, size_t len)
{
  while (len > 0)
    {
      ssize_t n = write (fd, buf, len);
      if (n <= 0)
        {
          if (errno == EINTR)
            continue;
          return;
        }
      buf += n;
      len -= (size_t) n;
    }
}

int
main (int argc, char *argv[])
{
  for (int i = 1; i < argc; i++)
    {
      if (strcmp (argv[i], "--version") == 0 || strcmp (argv[i], "-V") == 0)
        {
          printf ("gnuai-api (GNU AI httpfs-translator) 0.1.2 — GPLv3+\n");
          return 0;
        }
      if (strcmp (argv[i], "--help") == 0 || strcmp (argv[i], "-h") == 0)
        {
          usage (stdout, argv[0]);
          return 0;
        }
      if (strcmp (argv[i], "--port") == 0 && i + 1 < argc)
        opt_port = argv[++i];
      else if (strcmp (argv[i], "--orchestrate") == 0 && i + 1 < argc)
        opt_orch = argv[++i];
      else if (strcmp (argv[i], "--db") == 0 && i + 1 < argc)
        opt_db = argv[++i];
      else
        {
          fprintf (stderr, "gnuai-api: unknown option: %s\n", argv[i]);
          usage (stderr, argv[0]);
          return 2;
        }
    }

  signal (SIGPIPE, SIG_IGN);

  char *end;
  long port = strtol (opt_port, &end, 10);
  if (end == opt_port || *end != '\0' || port < 1 || port > 65535)
    {
      fprintf (stderr, "gnuai-api: invalid port: %s\n", opt_port);
      return 2;
    }

  int lfd = socket (AF_INET, SOCK_STREAM, 0);
  if (lfd < 0)
    {
      perror ("socket");
      return 1;
    }
  int one = 1;
  setsockopt (lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  struct sockaddr_in addr;
  memset (&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl (INADDR_LOOPBACK);
  addr.sin_port = htons ((unsigned short) port);
  if (bind (lfd, (struct sockaddr *) &addr, sizeof addr) < 0)
    {
      perror ("bind");
      return 1;
    }
  if (listen (lfd, 8) < 0)
    {
      perror ("listen");
      return 1;
    }
  fprintf (stderr, "gnuai-api: listening on 127.0.0.1:%ld "
           "(orchestrate=%s db=%s)\n", port, opt_orch, opt_db);

  static char req[API_REQ_MAX];
  static char resp[API_REQ_MAX + 512];

  for (;;)
    {
      int cfd = accept (lfd, NULL, NULL);
      if (cfd < 0)
        {
          if (errno == EINTR)
            continue;
          perror ("accept");
          return 1;
        }
      size_t used = 0;
      ssize_t n;
      int done = 0;
      while (!done && used < sizeof req - 1
             && (n = read (cfd, req + used, sizeof req - 1 - used)) > 0)
        {
          used += (size_t) n;
          req[used] = '\0';
          /* A request line longer than 4 KiB is rejected at once
           * (414): api_parse_request cannot succeed on it, and waiting
           * for more bytes would deadlock against a client that waits
           * for our answer (Connection: close). */
          {
            const char *nl = memchr (req, '\n', used);
            size_t linelen = nl != NULL ? (size_t) (nl - req) : used;

            if (linelen > 4096)
              {
                {
                  static const char r414[] =
                    "HTTP/1.1 414 URI Too Long\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
                  send_all (cfd, r414, sizeof r414 - 1);
                }
                done = 1;
                break;
              }
          }
          /* answer as soon as the request is complete (headers +
           * Content-Length body) — do not wait for EOF, the client
           * waits for our response before closing (Connection: close) */
          char method[16], path[512];
          const char *body;
          size_t body_len;
          int prc = api_parse_request (req, used, method, sizeof method,
                                       path, sizeof path, &body, &body_len);

          if (prc == 0)
            {
              size_t rlen = api_handle (method, path, body, body_len,
                                        opt_orch, opt_db,
                                        resp, sizeof resp);
              if (rlen > 0)
                send_all (cfd, resp, rlen);
              done = 1;
            }
          else if (prc == -2)
            {
              static const char r413[] =
                "HTTP/1.1 413 Payload Too Large\r\n"
                "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
              send_all (cfd, r413, sizeof r413 - 1);
              done = 1;
            }
        }
      if (!done && used > 0)
        {
          static const char r400[] =
            "HTTP/1.1 400 Bad Request\r\n"
            "Content-Length: 2\r\nConnection: close\r\n\r\n{}";
          send_all (cfd, r400, sizeof r400 - 1);
        }
      close (cfd);
    }
}
