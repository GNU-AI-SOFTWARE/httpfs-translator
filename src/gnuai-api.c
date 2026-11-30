/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Ivanenka <claire@gnu-ai.org> */

/* gnuai-api.c — phase E4: a minimal HTTP/JSON API in front of the
 * GNU AI translator nodes (pure POSIX sockets, builds and runs on
 * GNU/Hurd and on any Linux host, no Hurd libraries).
 *
 *   gnuai-api --port 8080 --orchestrate /orchestrate --db /db
 *
 * Routes (contracts identical to the file protocol — the JSON body of
 * the request IS the command line written to the node):
 *
 *   POST /run          -> /orchestrate   (body = the run descriptor)
 *   POST /watch        -> /orchestrate   (body optional)
 *   POST /conversation -> /orchestrate
 *   POST /shard        -> /orchestrate   (phase E3)
 *   POST /replay       -> /orchestrate
 *   GET  /status       -> /orchestrate   {"command": "status"}
 *   GET  /history      -> /orchestrate
 *   POST /feedback     -> /db           (body = the feedback record)
 *   GET  /health       -> {"status": "ok"} (no node involved)
 *
 * One request at a time (sequential accept loop), Connection: close.
 * The node is written with one append per command and read back
 * non-blocking; the node's answer is returned verbatim as
 * application/json.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define DEFAULT_PORT "8080"   /* string: printed with %s in usage */
#define REQ_MAX (1u << 20)          /* 1 MiB request cap, like the nodes */
#define NODE_READ_TIMEOUT_MS 3000

static const char *opt_port = "8080";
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

/* Write one command line to a translator node and read its answer.
 * Returns the answer length, or -1 with errno. */
static ssize_t
node_roundtrip (const char *node, const char *cmd, size_t cmd_len,
                char *out, size_t out_cap)
{
  int fd = open (node, O_WRONLY | O_APPEND);
  if (fd < 0)
    return -1;
  ssize_t w = write (fd, cmd, cmd_len);
  if (w >= 0 && (size_t) w < cmd_len)
    errno = EIO;
  if (w != (ssize_t) cmd_len)
    {
      int e = errno;
      close (fd);
      errno = e;
      return -1;
    }
  /* the command line must end with exactly one newline */
  if (cmd_len == 0 || cmd[cmd_len - 1] != '\n')
    {
      ssize_t w2 = write (fd, "\n", 1);
      if (w2 != 1)
        {
          int e = errno;
          close (fd);
          errno = e;
          return -1;
        }
    }
  close (fd);

  fd = open (node, O_RDONLY | O_NONBLOCK);
  if (fd < 0)
    return -1;
  size_t total = 0;
  for (int waited = 0; waited < NODE_READ_TIMEOUT_MS;)
    {
      struct pollfd pfd = { fd, POLLIN, 0 };
      int pr = poll (&pfd, 1, 100);
      if (pr < 0)
        {
          if (errno == EINTR)
            continue;
          break;
        }
      waited += 100;
      if (pr == 0)
        continue;
      ssize_t n = read (fd, out + total, out_cap - 1 - total);
      if (n > 0)
        {
          total += (size_t) n;
          if (total >= out_cap - 1)
            break;
        }
      else if (n == 0)
        break;
      else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        break;
    }
  close (fd);
  out[total] = '\0';
  return (ssize_t) total;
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

static void
send_response_ct (int fd, int code, const char *reason, const char *ctype,
                  const char *body, size_t body_len)
{
  char head[512];
  int hl = snprintf (head, sizeof head,
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %zu\r\n"
                     "Connection: close\r\n\r\n",
                     code, reason, ctype, body_len);
  if (hl > 0)
    send_all (fd, head, (size_t) hl);
  if (body_len > 0)
    send_all (fd, body, body_len);
}

static void
send_response (int fd, int code, const char *reason,
               const char *body, size_t body_len)
{
  send_response_ct (fd, code, reason, "application/json", body, body_len);
}

/* Route one request.  Returns 0 when answered. */
static void
handle (int fd, const char *method, const char *path,
        const char *body, size_t body_len)
{
  static char answer[REQ_MAX];
  char cmd[REQ_MAX + 32];

  if (strcmp (path, "/health") == 0)
    {
      const char *ok = "{\"status\": \"ok\"}";
      send_response (fd, 200, "OK", ok, strlen (ok));
      return;
    }

  const char *node = opt_orch;
  if (strcmp (path, "/feedback") == 0)
    node = opt_db;
  else if (strcmp (path, "/run") != 0 && strcmp (path, "/watch") != 0
           && strcmp (path, "/conversation") != 0
           && strcmp (path, "/shard") != 0
           && strcmp (path, "/replay") != 0
           && strcmp (path, "/status") != 0
           && strcmp (path, "/history") != 0
           && strcmp (path, "/autolearn") != 0
           && strcmp (path, "/metrics") != 0)
    {
      const char *nf = "{\"error\": \"not found\", \"path\": \"...\"}";
      char buf[256];
      int n = snprintf (buf, sizeof buf,
                        "{\"error\": \"not found\", \"path\": \"%s\"}", path);
      if (n > 0)
        send_response (fd, 404, "Not Found", buf, (size_t) n);
      else
        send_response (fd, 404, "Not Found", nf, strlen (nf));
      return;
    }

  /* The body is the command; GET routes get a default command object. */
  size_t clen;
  if (body_len > 0)
    {
      if (body_len > REQ_MAX - 2)
        {
          send_response (fd, 413, "Payload Too Large", "{}", 2);
          return;
        }
      memcpy (cmd, body, body_len);
      clen = body_len;
      while (clen > 0 && (cmd[clen - 1] == '\n' || cmd[clen - 1] == '\r'
                          || cmd[clen - 1] == ' '))
        clen--;
    }
  else
    {
      const char *name = path + 1;      /* "/watch" -> "watch" */
      int n = snprintf (cmd, sizeof cmd, "{\"command\": \"%s\"}", name);
      clen = (size_t) n;
    }

  ssize_t alen = node_roundtrip (node, cmd, clen, answer, sizeof answer);
  if (alen < 0)
    {
      char buf[256];
      int n = snprintf (buf, sizeof buf,
                        "{\"error\": \"node unreachable\", \"node\": \"%s\"}",
                        node);
      send_response (fd, 502, "Bad Gateway", buf, (size_t) n);
      return;
    }
  if (strcmp (path, "/metrics") == 0)
    send_response_ct (fd, 200, "OK", "text/plain; version=0.0.4",
                      answer, (size_t) alen);
  else
    send_response (fd, 200, "OK", answer, (size_t) alen);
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
  addr.sin_port = htons ((unsigned short) atoi (opt_port));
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
  fprintf (stderr, "gnuai-api: listening on 127.0.0.1:%s "
           "(orchestrate=%s db=%s)\n", opt_port, opt_orch, opt_db);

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
      static char req[REQ_MAX];
      size_t used = 0;
      /* read until end of headers, then Content-Length bytes */
      size_t header_end = 0, content_length = 0;
      for (;;)
        {
          ssize_t n = read (cfd, req + used, sizeof req - 1 - used);
          if (n <= 0)
            break;
          used += (size_t) n;
          req[used] = '\0';
          if (!header_end)
            {
              char *he = strstr (req, "\r\n\r\n");
              if (he)
                {
                  header_end = (size_t) (he - req) + 4;
                  char *cl = strcasestr (req, "Content-Length:");
                  if (cl)
                    content_length = (size_t) strtoul (cl + 15, NULL, 10);
                }
            }
          if (header_end && used >= header_end + content_length)
            break;
          if (used >= sizeof req - 1)
            break;
        }
      if (used == 0)
        {
          close (cfd);
          continue;
        }
      char method[16] = "", path[512] = "";
      if (sscanf (req, "%15s %511s", method, path) == 2)
        handle (cfd, method, path, req + header_end, used - header_end);
      else
        send_response (cfd, 400, "Bad Request", "{}", 2);
      close (cfd);
    }
}
