#define _DEFAULT_SOURCE
/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* api-core.c — shared core of gnuai-api (phase E4): HTTP request
 * parsing and routing onto the /orchestrate and /db nodes.  Pure
 * POSIX, no sockets: the TCP front-end and the Hurd translator
 * front-end both call api_handle(). */

#include "api-core.h"
/*
 * ---------------------------------------------------------------------
 *  DEVELOPER NOTE (Delannoy style)
 * ---------------------------------------------------------------------
 *  Role of this file: the HTTP/JSON core of gnuai-api (phase E4),
 *  shared between the TCP front-end (gnuai-api.c) and the Hurd
 *  translator (api-trivfs-hooks.c).  api_parse_request() splits a
 *  raw request; api_handle() routes it to /orchestrate or /db.
 *
 *  Safety rules (audit):
 *    - the HTTP version is validated (1.0/1.1 only);
 *    - two Content-Length headers = refusal (smuggling);
 *    - Transfer-Encoding (any spelling/spacing) = refusal;
 *    - obs-fold continuation lines and whitespace before the ':'
 *      of a field name = refusal (RFC 7230 §3.2.4, smuggling);
 *    - a Content-Length value must be one integer + optional
 *      whitespace, nothing else;
 *    - a Content-Length above API_REQ_MAX returns -2, translated
 *      to 413 by the front-ends (never a silent clamp);
 *    - the path of a GET request is escaped (json_escape) before
 *      entering the command object {"command": "..."}: a path
 *      containing a double quote must not inject JSON.
 * ---------------------------------------------------------------------
 */

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define NODE_READ_TIMEOUT_MS 30000

/* api_parse_request return codes: 0 = ok, -1 = malformed (answer 400),
 * -2 = declared body too large (answer 413), -3 = incomplete: the
 * buffer holds a valid prefix but the request is not fully arrived yet
 * (no CRLFCRLF yet, or the declared body is still missing bytes) —
 * the caller should read more, not answer. */

/* Copy s into dst as JSON string content (no surrounding quotes),
 * escaping per RFC 8259.  Returns the length written, or
 * (size_t) -1 when it does not fit in cap. */
static size_t
json_escape (char *dst, size_t cap, const char *s)
{
  static const char hex[] = "0123456789abcdef";
  size_t n = 0;

  for (; *s != '\0'; s++)
    {
      unsigned char c = (unsigned char) *s;
      const char *rep = NULL;
      char tmp[8];

      switch (c)
        {
        case '"':  rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\b': rep = "\\b";  break;
        case '\f': rep = "\\f";  break;
        case '\n': rep = "\\n";  break;
        case '\r': rep = "\\r";  break;
        case '\t': rep = "\\t";  break;
        default:
          if (c < 0x20)
            {
              tmp[0] = '\\'; tmp[1] = 'u'; tmp[2] = '0'; tmp[3] = '0';
              tmp[4] = hex[(c >> 4) & 0xF]; tmp[5] = hex[c & 0xF];
              tmp[6] = '\0';
              rep = tmp;
            }
          break;
        }
      if (rep == NULL)
        {
          if (n + 1 > cap)
            return (size_t) -1;
          dst[n++] = (char) c;
        }
      else
        {
          size_t rl = strlen (rep);

          if (n + rl > cap)
            return (size_t) -1;
          memcpy (dst + n, rep, rl);
          n += rl;
        }
    }
  return n;
}

int
api_parse_request (const char *req, size_t len,
                   char *method, size_t method_cap,
                   char *path, size_t path_cap,
                   const char **body, size_t *body_len)
{
  size_t header_end = 0, content_length = 0;
  const char *he = NULL;

  if (req == NULL || len == 0)
    return -1;

  /* request line: METHOD SP PATH SP HTTP/x.y CRLF — the version is
   * validated, only 1.0 and 1.1 are defined here.  A token that
   * runs to the end of the buffer is not terminated yet: the request
   * is merely incomplete (-3), more bytes may still arrive. */
  {
    size_t i = 0;
    while (i < len && req[i] != ' ' && req[i] != '\r' && req[i] != '\n')
      i++;
    if (i == 0 || i >= method_cap)
      return -1;
    if (i >= len)
      return -3;                    /* request line not fully arrived */
    memcpy (method, req, i);
    method[i] = '\0';
    while (i < len && req[i] == ' ')
      i++;
    size_t ps = i;
    while (i < len && req[i] != ' ' && req[i] != '\r' && req[i] != '\n')
      i++;
    if (i == ps || i - ps >= path_cap)
      return -1;
    if (i >= len)
      return -3;                    /* request line not fully arrived */
    memcpy (path, req + ps, i - ps);
    path[i - ps] = '\0';
    /* skip the SP before the version, then require HTTP/1.0 or 1.1 */
    while (i < len && req[i] == ' ')
      i++;
    size_t vs = i;
    while (i < len && req[i] != '\r' && req[i] != '\n')
      i++;
    if (i >= len)
      return -3;                    /* version token unterminated */
    size_t vl = i - vs;
    if (vl != 8 || memcmp (req + vs, "HTTP/1.", 7) != 0
        || (req[vs + 7] != '0' && req[vs + 7] != '1'))
      return -1;                    /* unknown HTTP version */
  }

  /* headers: find the end, then Content-Length (exactly one) */
  {
    const char *p = req;
    const char *end = req + len;
    while (p + 4 <= end)
      {
        if (p[0] == '\r' && p[1] == '\n' && p[2] == '\r' && p[3] == '\n')
          {
            he = p;
            break;
          }
        p++;
      }
    if (he == NULL)
      return -3;                    /* incomplete: header block not
                                       fully arrived yet */
    header_end = (size_t) (he - req) + 4;

    /* Header fields start AFTER the request line: a field name that
       happens to open the request line is not a header.  The
       request line itself never contains '\n', so the first '\n' of
       the buffer ends it (it may sit right at HE when the header
       section is empty). */
    const char *hs = memchr (req, '\n', len);
    if (hs == NULL)
      return -1;
    hs++;   /* first header line; the loop below stops at HE, so an
               empty header section simply iterates zero times */

    const char *cl = NULL;
    int n_cl = 0;
    for (const char *line = hs; line < he; )
      {
        const char *eol = memchr (line, '\n', (size_t) (he - line));
        if (eol == NULL)
          eol = he;                 /* cannot happen; stay safe */
        size_t llen = (size_t) (eol - line);

        /* obs-fold continuation line: forbidden in requests
           (RFC 7230 §3.2.4).  A folded "Content-Length:" is a classic
           smuggling vector — reject the whole request. */
        if (llen > 0 && (line[0] == ' ' || line[0] == '\t'))
          return -1;

        /* field-name = token up to ':'.  Whitespace between the name
           and the colon is invalid (RFC 7230 §3.2.4) and a known
           parser-differential trick ("Transfer-Encoding : chunked"):
           reject it instead of mis-parsing the field. */
        const char *colon = memchr (line, ':', llen);
        if (colon != NULL)
          {
            size_t nlen = (size_t) (colon - line);
            bool bad_name = nlen == 0;

            for (size_t k = 0; k < nlen; k++)
              if (line[k] == ' ' || line[k] == '\t')
                bad_name = true;
            if (bad_name)
              return -1;
            if (nlen == 14 && strncasecmp (line, "Content-Length", 14) == 0)
              {
                /* a second Content-Length is a smuggling vector */
                if (++n_cl > 1)
                  return -1;
                cl = colon + 1;
              }
            else if (nlen == 17
                     && strncasecmp (line, "Transfer-Encoding", 17) == 0)
              /* chunked bodies are not supported: reject instead of
                 guessing, whatever the spacing around the colon */
              return -1;
          }
        line = eol + 1;
      }
    if (cl != NULL)
      {
        char numbuf[24];
        size_t n = 0;

        while (cl < he && (*cl == ' ' || *cl == '\t'))
          cl++;
        while (cl < he && *cl >= '0' && *cl <= '9' && n < sizeof numbuf - 1)
          numbuf[n++] = *cl++;
        numbuf[n] = '\0';
        if (n == 0)
          return -1;                /* Content-Length without digits */
        /* only optional whitespace may follow the digits:
           "Content-Length: 2 999" is a list, not a length */
        while (cl < he && (*cl == ' ' || *cl == '\t'))
          cl++;
        if (cl < he && *cl != '\r' && *cl != '\n')
          return -1;                /* trailing garbage in the value */
        content_length = strtoul (numbuf, NULL, 10);
      }
    /* declared larger than the cap: refuse, do not silently clamp
     * (clamping would accept the request and ignore the extra bytes) */
    if (content_length > API_REQ_MAX)
      return -2;
  }

  if (len < header_end + content_length)
    return -3;                      /* incomplete: body still missing
                                       bytes — read more, do not 400 */
  *body = req + header_end;
  *body_len = content_length;
  return 0;
}

/* Write one command line to a translator node and read its answer. */
static ssize_t
node_roundtrip (const char *node, const char *cmd, size_t cmd_len,
                char *out, size_t out_cap)
{
  /* Host test emulation (tests/e2e-env.sh): when the node has a ".in"
   * sibling file, commands append there and the answer is read from
   * the ".out" sibling (a growing regular file).  On the Hurd no
   * such siblings exist and the node itself is used both ways. */
  char wpath[600], rpath[600];
  /* a node path too long for the buffer must fail (502), never be
     silently truncated into a different file */
  if (snprintf (wpath, sizeof wpath, "%s.in", node) >= (int) sizeof wpath
      || snprintf (rpath, sizeof rpath, "%s.out", node) >= (int) sizeof rpath)
    return -1;
  if (access (wpath, F_OK) != 0)
    {
      strncpy (wpath, node, sizeof wpath - 1);
      wpath[sizeof wpath - 1] = '\0';
      strncpy (rpath, node, sizeof rpath - 1);
      rpath[sizeof rpath - 1] = '\0';
    }
  /* Host emulation: remember the answer-file size BEFORE writing the
   * command — the engine may append its answer before we open the
   * read side, and we must not skip it. */
  off_t base = 0;
  int host_pair = strcmp (rpath, node) != 0;
  if (host_pair)
    {
      int bfd = open (rpath, O_RDONLY);
      if (bfd >= 0)
        {
          struct stat st;
          if (fstat (bfd, &st) == 0)
            base = st.st_size;
          close (bfd);
        }
    }
  int fd = open (wpath, O_WRONLY | O_APPEND);
  if (fd < 0)
    return -1;
  ssize_t w = write (fd, cmd, cmd_len);
  if (w != (ssize_t) cmd_len)
    {
      int e = errno;
      close (fd);
      errno = e;
      return -1;
    }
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

  fd = open (rpath, O_RDONLY | O_NONBLOCK);
  if (fd < 0)
    return -1;
  size_t total = 0;
  /* Host emulation: rpath is a growing file — skip what was already
   * there before our command and wait for the engine's new bytes. */
  if (host_pair && base > 0 && lseek (fd, base, SEEK_SET) < 0)
    base = 0;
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
          /* the protocol is one line per answer: stop as soon as the
           * line is complete instead of waiting out the full timeout */
          if (memchr (out, '\n', total) != NULL || total >= out_cap - 1)
            break;
        }
      else if (n == 0)
        {
          /* host emulation (.out file): EOF just means the engine has
           * not appended the answer yet — keep polling until the
           * timeout instead of returning an empty answer */
          if (strcmp (rpath, node) == 0)
            break;
          /* poll() on a regular file returns at once: sleep for real
           * or "waited" would inflate in a busy spin */
          usleep (100000);
          waited += 100;
          continue;
        }
      else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
        break;
    }
  close (fd);
  out[total] = '\0';
  return (ssize_t) total;
}

/* Append a formatted response body part; returns new length or 0 on
 * overflow (never truncate). */
static size_t
appendf (char *out, size_t cap, size_t off, const char *fmt, ...)
{
  va_list ap;
  va_start (ap, fmt);
  int w = vsnprintf (out + off, cap - off, fmt, ap);
  va_end (ap);
  if (w < 0 || (size_t) w >= cap - off)
    return 0;
  return off + (size_t) w;
}

/* api_simple_error — the canned answer for a request that never
 * reached api_handle: PRC is the api_parse_request result
 * (-1 malformed -> 400, -2 body too large -> 413).  Shared by all
 * three front-ends so the bytes on the wire are identical everywhere.
 * Returns the response length, 0 if it does not fit. */
size_t
api_simple_error (int prc, char *out, size_t out_cap)
{
  static const char bad[] =
      "HTTP/1.1 400 Bad Request\r\nContent-Length: 2\r\n"
      "Connection: close\r\n\r\n{}";
  static const char r413[] =
      "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 2\r\n"
      "Connection: close\r\n\r\n{}";
  const char *msg = prc == -2 ? r413 : bad;
  size_t ml = prc == -2 ? sizeof r413 - 1 : sizeof bad - 1;

  if (ml > out_cap)
    return 0;
  memcpy (out, msg, ml);
  return ml;
}

size_t
api_handle (const char *method, const char *path,
            const char *body, size_t body_len,
            const char *orch_node, const char *db_node,
            char *out, size_t out_cap)
{
  /* stack, not static: the trivfs front-end can serve concurrent
     protids, and a static buffer would let requests clobber each
     other's responses */
  char answer[API_REQ_MAX];
  char cmd[API_REQ_MAX + 32];
  char nf[1200];               /* 404 body buffer, function scope:
                                  rbody may point at it after a goto */
  int code;
  const char *reason, *ctype;
  const char *rbody;
  size_t rlen, off;

  /* only GET, HEAD and POST are defined; anything else is a clean
   * 405 (HEAD is answered like GET — curl -I relies on it) */
  if (strcmp (method, "GET") != 0 && strcmp (method, "HEAD") != 0
      && strcmp (method, "POST") != 0)
    {
      rbody = "{\"error\": \"method not allowed\"}";
      rlen = strlen (rbody);
      code = 405; reason = "Method Not Allowed";
      ctype = "application/json";
      goto respond;
    }

  if (strcmp (path, "/health") == 0)
    {
      rbody = "{\"status\": \"ok\"}";
      rlen = strlen (rbody);
      code = 200; reason = "OK"; ctype = "application/json";
      goto respond;
    }

  const char *node = orch_node;
  if (strcmp (path, "/feedback") == 0 || strcmp (path, "/train") == 0)
    node = db_node;             /* /feedback, /train: rows go to /db */
  else if (strcmp (path, "/run") != 0 && strcmp (path, "/watch") != 0
           && strcmp (path, "/conversation") != 0
           && strcmp (path, "/shard") != 0
           && strcmp (path, "/replay") != 0
           && strcmp (path, "/status") != 0
           && strcmp (path, "/history") != 0
           && strcmp (path, "/autolearn") != 0
           && strcmp (path, "/metrics") != 0
           && strcmp (path, "/agent") != 0      /* phase 4.5 world agent */
           && strcmp (path, "/upgrade") != 0)   /* phase 5.3: canary */
    {
      /* the path is data, never JSON syntax: escape it */
      size_t fn = 0;
      const char *head = "{\"error\": \"not found\", \"path\": \"";
      const char *tail = "\"}";
      memcpy (nf + fn, head, strlen (head));
      fn += strlen (head);
      for (const unsigned char *pp = (const unsigned char *) path;
           *pp != '\0' && fn + 7 < sizeof nf - 4; pp++)
        {
          if (*pp == '"' || *pp == '\\' || *pp < 0x20)
            {
              char tmp[8];
              snprintf (tmp, sizeof tmp, "\\u%04x", *pp);
              memcpy (nf + fn, tmp, 6);
              fn += 6;
            }
          else
            nf[fn++] = (char) *pp;
        }
      memcpy (nf + fn, tail, strlen (tail) + 1);
      fn += strlen (tail);
      rbody = nf;
      rlen = fn;
      code = 404; reason = "Not Found"; ctype = "application/json";
      goto respond;
    }

  /* The body is the command; GET routes get a default command object. */
  size_t clen;
  if (body_len > 0)
    {
      if (body_len > API_REQ_MAX - 2)
        {
          rbody = "{}";
          rlen = 2;
          code = 413; reason = "Payload Too Large";
          ctype = "application/json";
          goto respond;
        }
      memcpy (cmd, body, body_len);
      clen = body_len;
      while (clen > 0 && (cmd[clen - 1] == '\n' || cmd[clen - 1] == '\r'
                          || cmd[clen - 1] == ' '))
        clen--;
    }
  else
    {
      /* "/watch" -> "watch": the path is data, never JSON syntax —
       * escape it before embedding it in the command object. */
      const char *name = path + 1;
      size_t n = sizeof "{\"command\": \"" - 1;

      memcpy (cmd, "{\"command\": \"", n);
      {
        size_t e = json_escape (cmd + n, sizeof cmd - n - 3, name);

        if (e == (size_t) -1)
          {
            rbody = "{\"error\": \"bad request\"}";
            rlen = strlen (rbody);
            code = 400; reason = "Bad Request"; ctype = "application/json";
            goto respond;
          }
        n += e;
      }
      cmd[n++] = '"';
      cmd[n++] = '}';
      cmd[n] = '\0';
      clen = n;
    }
  (void) method;

  ssize_t alen = node_roundtrip (node, cmd, clen, answer, sizeof answer);
  if (alen < 0)
    {
      char buf[600];
      size_t n = 0;
      const char *head = "{\"error\": \"node unreachable\", \"node\": \"";

      memcpy (buf, head, strlen (head));
      n = strlen (head);
      {
        size_t e = json_escape (buf + n, sizeof buf - n - 3, node);

        if (e == (size_t) -1)
          e = 0;
        n += e;
      }
      buf[n++] = '"';
      buf[n++] = '}';
      buf[n] = '\0';
      rbody = buf;
      rlen = n;
      code = 502; reason = "Bad Gateway"; ctype = "application/json";
      goto respond;
    }
  rbody = answer;
  rlen = (size_t) alen;
  code = 200; reason = "OK";
  ctype = (strcmp (path, "/metrics") == 0) ? "text/plain; version=0.0.4"
                                          : "application/json";

respond:
  off = appendf (out, out_cap, 0,
                 "HTTP/1.1 %d %s\r\nContent-Type: %s\r\n"
                 "Content-Length: %zu\r\nConnection: close\r\n\r\n",
                 code, reason, ctype, rlen);
  if (off == 0)
    return 0;
  if (rlen > 0)
    {
      if (off + rlen > out_cap)
        return 0;
      memcpy (out + off, rbody, rlen);
      off += rlen;
    }
  return off;
}
