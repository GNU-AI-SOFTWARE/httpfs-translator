/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* gnuai-api.c — phase E4 + 9.3: TCP front-end of the GNU AI HTTP/JSON API.
 * Pure POSIX sockets; runs on GNU/Hurd and any Linux host as an
 * ordinary process.  All routing lives in api-core.c, shared with the
 * Hurd translator front-end (gnuai-api-translator, node /api).
 *
 *   gnuai-api --port 8080 --orchestrate /orchestrate --db /db
 *   gnuai-api --port 8443 --tls --cert server.crt --key server.key ...
 *
 * One request at a time (sequential accept loop), Connection: close.
 * The request body IS the command line written to the node; the node's
 * answer is returned verbatim (full HTTP response built by api-core).
 *
 * Phase 9.3: TLS support via OpenSSL (--tls --cert --key).  Without
 * --tls, plain HTTP as before.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "api-core.h"

#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifdef HAVE_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#endif

#define DEFAULT_PORT "8080"   /* string: printed with %s in usage */

/* Slowloris guard: total wall-clock budget for reading one request
 * (headers + body) on one connection, and per syscall timeout
 * backstop.  The accept loop is sequential, so without this a single
 * client dribbling bytes would block the whole server forever. */
#define REQ_TIMEOUT_S 30

/* send_all backstop: a TLS peer that never becomes writable must not
 * spin the WANT_WRITE loop forever — bound it by a wall-clock
 * deadline AND a retry count. */
#define SEND_MAX_RETRIES 10000

/* --- Optional bearer-token authentication ----------------------------
 * The API binds 127.0.0.1, but ANY local process can connect, and the
 * request body is a verbatim command line for /orchestrate or /db.
 * When a token is configured (env GNUAI_API_TOKEN, or file
 * GNUAI_API_TOKEN_FILE, or /root/.gnuai-api-token when present), every
 * request must carry "Authorization: Bearer <token>"; otherwise the
 * request gets 401.  Without a configured token the API stays open
 * (development default) and logs a one-time warning. */
static char api_token[256];
static int api_token_required;

static void
load_api_token (void)
{
  const char *env = getenv ("GNUAI_API_TOKEN");
  const char *file = getenv ("GNUAI_API_TOKEN_FILE");
  FILE *f;

  api_token[0] = '\0';
  if (env != NULL && env[0] != '\0')
    {
      snprintf (api_token, sizeof api_token, "%s", env);
      api_token_required = 1;
      return;
    }
  if (file == NULL)
    {
      if (access ("/root/.gnuai-api-token", R_OK) == 0)
        file = "/root/.gnuai-api-token";
      else
        return;
    }
  f = fopen (file, "r");
  if (f == NULL)
    return;
  if (fgets (api_token, sizeof api_token, f) != NULL)
    {
      size_t l = strlen (api_token);
      while (l > 0 && (api_token[l - 1] == '\n' || api_token[l - 1] == '\r'))
        api_token[--l] = '\0';
      if (l > 0)
        api_token_required = 1;
    }
  fclose (f);
}

/* constant-time compare over n bytes */
static int
ct_equal (const char *a, const char *b, size_t n)
{
  volatile unsigned char d = 0;
  size_t i;
  for (i = 0; i < n; i++)
    d |= (unsigned char) a[i] ^ (unsigned char) b[i];
  return d == 0;
}

/* Check the Authorization header of the raw request.  Returns 1 when
   authorized (or no token configured), 0 otherwise. */
static int
check_auth (const char *req, size_t used)
{
  const char *p = req;
  const char *end = req + used;
  size_t tl;

  if (!api_token_required)
    return 1;
  tl = strlen (api_token);
  while (p < end)
    {
      const char *eol = memchr (p, '\n', (size_t) (end - p));
      size_t linelen = eol != NULL ? (size_t) (eol - p) : (size_t) (end - p);

      if (linelen > 14 && strncasecmp (p, "Authorization:", 14) == 0)
        {
          const char *v = p + 14;
          const char *vend = p + linelen;
          while (v < vend && (*v == ' ' || *v == '\t'))
            v++;
          if ((size_t) (vend - v) > 7
              && strncasecmp (v, "Bearer ", 7) == 0)
            {
              v += 7;
              while (v < vend && (*v == ' ' || *v == '\t'))
                v++;
              /* strip trailing CR */
              if (vend > v && vend[-1] == '\r')
                vend--;
              if ((size_t) (vend - v) == tl)
                return ct_equal (v, api_token, tl);
              return 0;
            }
          return 0;
        }
      if (eol == NULL)
        break;
      p = eol + 1;
    }
  return 0;
}

static long
now_ms (void)
{
  struct timespec ts;
  clock_gettime (CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static const char *opt_port = DEFAULT_PORT;
static const char *opt_orch = "/orchestrate";
static const char *opt_db = "/db";
static int opt_tls = 0;              /* phase 9.3: --tls */
static const char *opt_cert = NULL;  /* phase 9.3: --cert PATH */
static const char *opt_key = NULL;   /* phase 9.3: --key PATH */

#ifdef HAVE_OPENSSL
static SSL_CTX *ssl_ctx = NULL;
#endif

static void
usage (FILE *out, const char *prog)
{
  fprintf (out,
           "Usage: %s [OPTIONS]\n"
           "  --port N           TCP port to listen on (default %s)\n"
           "  --orchestrate PATH /orchestrate node (default %s)\n"
           "  --db PATH          /db node (default %s)\n"
#ifdef HAVE_OPENSSL
           "  --tls              enable TLS/HTTPS (phase 9.3)\n"
           "  --cert PATH        TLS certificate (PEM, required with --tls)\n"
           "  --key PATH         TLS private key (PEM, required with --tls)\n"
#endif
           "  -h, --help         display this help and exit\n"
           "  -V, --version      output version information and exit\n",
           prog, DEFAULT_PORT, "/orchestrate", "/db");
}

/* Phase 9.3: initialize OpenSSL context for TLS server */
static int
tls_init (void)
{
#ifdef HAVE_OPENSSL
  SSL_library_init ();
  SSL_load_error_strings ();
  OpenSSL_add_all_algorithms ();

  ssl_ctx = SSL_CTX_new (TLS_server_method ());
  if (ssl_ctx == NULL)
    {
      fprintf (stderr, "gnuai-api: SSL_CTX_new failed\n");
      return -1;
    }

  /* Modern TLS only: TLS 1.2+ */
  SSL_CTX_set_min_proto_version (ssl_ctx, TLS1_2_VERSION);

  /* AEAD-only cipher suites for TLS 1.2 (GCM / ChaCha20-Poly1305,
   * all with ephemeral ECDHE key exchange: no CBC, no static RSA),
   * and no renegotiation at all.  (TLS 1.3 suites are AEAD-only by
   * design and are not governed by the cipher list.) */
  SSL_CTX_set_cipher_list (ssl_ctx,
                           "ECDHE-ECDSA-AES128-GCM-SHA256:"
                           "ECDHE-RSA-AES128-GCM-SHA256:"
                           "ECDHE-ECDSA-AES256-GCM-SHA384:"
                           "ECDHE-RSA-AES256-GCM-SHA384:"
                           "ECDHE-ECDSA-CHACHA20-POLY1305:"
                           "ECDHE-RSA-CHACHA20-POLY1305");
  SSL_CTX_set_options (ssl_ctx, SSL_OP_NO_RENEGOTIATION);

  if (SSL_CTX_use_certificate_file (ssl_ctx, opt_cert, SSL_FILETYPE_PEM) <= 0)
    {
      fprintf (stderr, "gnuai-api: cannot load certificate %s\n", opt_cert);
      ERR_print_errors_fp (stderr);
      return -1;
    }
  if (SSL_CTX_use_PrivateKey_file (ssl_ctx, opt_key, SSL_FILETYPE_PEM) <= 0)
    {
      fprintf (stderr, "gnuai-api: cannot load private key %s\n", opt_key);
      ERR_print_errors_fp (stderr);
      return -1;
    }
  if (SSL_CTX_check_private_key (ssl_ctx) <= 0)
    {
      fprintf (stderr, "gnuai-api: private key does not match certificate\n");
      return -1;
    }
  fprintf (stderr, "gnuai-api: TLS enabled (cert=%s)\n", opt_cert);
  return 0;
#else
  fprintf (stderr, "gnuai-api: TLS support not compiled in (install libssl-dev)\n");
  return -1;
#endif
}

/* Phase 9.3: connection abstraction — plain fd or TLS */
typedef struct
  {
    int fd;
#ifdef HAVE_OPENSSL
    SSL *ssl;
#endif
  } conn_t;

static ssize_t
conn_read (conn_t *c, void *buf, size_t len)
{
#ifdef HAVE_OPENSSL
  if (c->ssl != NULL)
    {
      int r = SSL_read (c->ssl, buf, (int) len);
      return r > 0 ? (ssize_t) r : -1;
    }
#endif
  return read (c->fd, buf, len);
}

static void
send_all (conn_t *c, const char *buf, size_t len)
{
#ifdef HAVE_OPENSSL
  if (c->ssl != NULL)
    {
      const char *p = buf;
      /* WANT_WRITE can repeat indefinitely on a stalled peer: cap the
         loop by a deadline and a retry count, then give up. */
      long deadline = now_ms () + REQ_TIMEOUT_S * 1000L;
      int retries = 0;
      while (len > 0)
        {
          int n = SSL_write (c->ssl, p, (int) len);
          if (n <= 0)
            {
              if (SSL_get_error (c->ssl, n) == SSL_ERROR_WANT_WRITE
                  && ++retries <= SEND_MAX_RETRIES
                  && now_ms () < deadline)
                continue;
              return;
            }
          p += n;
          len -= (size_t) n;
        }
      return;
    }
#endif
  while (len > 0)
    {
      ssize_t n = write (c->fd, buf, len);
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
conn_close (conn_t *c)
{
#ifdef HAVE_OPENSSL
  if (c->ssl != NULL)
    {
      SSL_shutdown (c->ssl);
      SSL_free (c->ssl);
    }
#endif
  close (c->fd);
}

int
main (int argc, char *argv[])
{
  for (int i = 1; i < argc; i++)
    {
      if (strcmp (argv[i], "--version") == 0 || strcmp (argv[i], "-V") == 0)
        {
          printf ("gnuai-api (GNU AI httpfs-translator) %s — GPLv3+\n",
                  VERSION);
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
#ifdef HAVE_OPENSSL
      else if (strcmp (argv[i], "--tls") == 0)
        opt_tls = 1;
      else if (strcmp (argv[i], "--cert") == 0 && i + 1 < argc)
        opt_cert = argv[++i];
      else if (strcmp (argv[i], "--key") == 0 && i + 1 < argc)
        opt_key = argv[++i];
#endif
      else
        {
          fprintf (stderr, "gnuai-api: unknown option: %s\n", argv[i]);
          usage (stderr, argv[0]);
          return 2;
        }
    }

  /* Phase 9.3: TLS setup */
  if (opt_tls)
    {
      if (opt_cert == NULL || opt_key == NULL)
        {
          fprintf (stderr, "gnuai-api: --tls requires --cert and --key\n");
          return 2;
        }
      if (tls_init () != 0)
        return 1;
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
  load_api_token ();
  if (api_token_required)
    fprintf (stderr, "gnuai-api: bearer-token auth ENABLED\n");
  else
    fprintf (stderr, "gnuai-api: WARNING no API token configured "
             "(set GNUAI_API_TOKEN or /root/.gnuai-api-token): "
             "the API is open to every local process\n");
  fprintf (stderr, "gnuai-api: listening on 127.0.0.1:%ld%s "
           "(orchestrate=%s db=%s)\n", port, opt_tls ? " [TLS]" : "",
           opt_orch, opt_db);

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

      /* Per-syscall timeout backstop (also bounds a blocking
         SSL_accept/SSL_read on a stalled client). */
      struct timeval tv;
      tv.tv_sec = REQ_TIMEOUT_S;
      tv.tv_usec = 0;
      setsockopt (cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
      setsockopt (cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

      conn_t conn;
      conn.fd = cfd;
#ifdef HAVE_OPENSSL
      conn.ssl = NULL;
      /* Phase 9.3: wrap the connection in TLS when enabled */
      if (opt_tls && ssl_ctx)
        {
          conn.ssl = SSL_new (ssl_ctx);
          SSL_set_fd (conn.ssl, cfd);
          if (SSL_accept (conn.ssl) <= 0)
            {
              fprintf (stderr, "gnuai-api: TLS handshake failed\n");
              ERR_print_errors_fp (stderr);
              conn_close (&conn);
              continue;
            }
        }
#endif

      size_t used = 0;
      ssize_t n;
      int done = 0;
      /* overall deadline for the whole request (anti-slowloris) */
      long deadline = now_ms () + REQ_TIMEOUT_S * 1000L;
      while (!done && used < sizeof req - 1)
        {
          long remain = deadline - now_ms ();
          if (remain <= 0)
            break;                  /* stalled client: give up */
          /* no decrypted bytes buffered (TLS): wait for the socket,
             but never past the deadline */
#ifdef HAVE_OPENSSL
          int wait_sock = conn.ssl == NULL || SSL_pending (conn.ssl) <= 0;
#else
          const int wait_sock = 1;
#endif
          if (wait_sock)
            {
              struct pollfd pfd = { cfd, POLLIN, 0 };
              int pr = poll (&pfd, 1, (int) (remain > 30000 ? 30000
                                                             : remain));
              if (pr <= 0)
                break;
            }
          n = conn_read (&conn, req + used, sizeof req - 1 - used);
          if (n <= 0)
            break;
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
                  send_all (&conn, r414, sizeof r414 - 1);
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
              if (!check_auth (req, used))
                {
                  static const char r401[] =
                    "HTTP/1.1 401 Unauthorized\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: 26\r\n"
                    "Connection: close\r\n\r\n"
                    "{\"error\": \"unauthorized\"}\n";
                  send_all (&conn, r401, sizeof r401 - 1);
                  done = 1;
                  continue;
                }
              size_t rlen = api_handle (method, path, body, body_len,
                                        opt_orch, opt_db,
                                        resp, sizeof resp);
              if (rlen > 0)
                send_all (&conn, resp, rlen);
              done = 1;
            }
          else if (prc == -3)
            {
              /* incomplete (fragmented) request: keep reading, the
               * rest may still arrive — only a malformed request
               * gets an immediate 400 */
              continue;
            }
          else
            {
              /* -1 malformed -> 400, -2 oversized body -> 413 */
              char err[128];
              size_t el = api_simple_error (prc, err, sizeof err);
              if (el > 0)
                send_all (&conn, err, el);
              done = 1;
            }
        }
      if (!done && used > 0)
        {
          char err[128];
          size_t el = api_simple_error (-1, err, sizeof err);
          if (el > 0)
            send_all (&conn, err, el);
        }
      /* conn_close handles both cases: TLS (SSL_shutdown/SSL_free on
         conn.ssl) and plain fd.  Never cast the fd to an SSL*: that
         is an invalid pointer dereference on every TLS connection. */
      conn_close (&conn);
    }
}
