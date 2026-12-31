/* SPDX-License-Identifier: GPL-3.0-or-later
 * SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/*
 * http.c — Implementation of the httpfs HTTP transport layer.
 *
 * "Transport layer" means exactly this: turn a URL into raw bytes,
 * and never interpret those bytes.  Content analysis (HTML, JSON,
 * ...) is delegated to the translators stacked on top of httpfs
 * (htmlfs, jsonfs, ...), as described in CONTEXT.md.
 *
 * The code is written in C23 and uses only POSIX interfaces for
 * everything that is not libcurl.  The three request flavors
 * (HEAD, full GET, ranged GET) share one implementation:
 * http_get_impl selects the method and the optional Range header.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include "http.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <curl/curl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

/* ------------------------------------------------------------------
 * Constants
 * ------------------------------------------------------------------ */

/* Reasonable limits for a non-interactive browser. */
constexpr long HTTP_CONNECT_TIMEOUT_S = 15;  /* connection setup     */
constexpr long HTTP_TOTAL_TIMEOUT_S   = 60;  /* whole transfer       */
constexpr long HTTP_MAX_REDIRECTS     = 10;

/* User-Agent string presented to servers. */
constexpr char HTTP_USER_AGENT[] = "GNU-AI-httpfs/0.3 (Hurd translator)";

/* A 206 answer may deliver at most the requested window plus this
   slack: anything much larger means the server ignored the Range
   header while claiming 206 (see http_get_impl). */
constexpr size_t HTTP_RANGE_BODY_SLACK = 64 * 1024;

/* The request flavors shared by the public functions. */
enum http_mode
{
    HTTP_MODE_GET,      /* plain GET, no Range header                */
    HTTP_MODE_HEAD,     /* HEAD: metadata only                        */
    HTTP_MODE_RANGE,    /* GET with a "Range: bytes=start-end" header */
    HTTP_MODE_META,     /* GET Range 0-0, body capped: probe fallback */
};

/* ------------------------------------------------------------------
 * Growable buffer — accumulator for received bytes
 * ------------------------------------------------------------------ */

/*
 * http_buf — an in-memory buffer that grows by doubling.
 *
 * The pair (data, len) describes the useful bytes; "cap" is the
 * allocated capacity.  The invariant  len <= cap  holds everywhere.
 */
struct http_buf
{
    char *data;
    size_t len;
    size_t cap;
};

/* SSRF guard (CURLOPT_OPENSOCKETFUNCTION): libcurl calls this for
   EVERY connection it makes, including each redirect hop, with the
   already-resolved address.  Refuse anything that is not global unicast:
   loopback (the API itself lives on 127.0.0.1:8080), RFC1918, CGNAT,
   link-local (incl. cloud metadata 169.254.169.254), IPv6 loopback /
   ULA / link-local, and IPv4-mapped IPv6.  Web content fetched through
   this translator must not reach internal services. */
static int
ssrf_open_socket (void *clientp, curlsocktype purpose,
                  struct curl_sockaddr *addr)
{
    (void) clientp;
    /* TEST-ONLY opt-out: the ranged-reads harness serves fixtures on
       127.0.0.1.  Never set this on a production translator. */
    static int allow_private = -1;
    if (allow_private < 0)
        allow_private = (getenv ("GNUAI_HTTP_ALLOW_PRIVATE") != NULL
                         && getenv ("GNUAI_HTTP_ALLOW_PRIVATE")[0] == '1');
    if (purpose != CURLSOCKTYPE_IPCXN)
        return CURL_SOCKET_BAD;
    /* TEST-ONLY opt-out path: curl 8.x requires the callback to
       return a real fd, not 0 */
    if (allow_private)
        return socket (addr->family, addr->socktype, addr->protocol);
    if (addr->family == AF_INET)
    {
        const struct sockaddr_in *sin = (const struct sockaddr_in *) &addr->addr;
        const uint32_t ip = ntohl (sin->sin_addr.s_addr);

        if ((ip >> 24) == 0        /* 0.0.0.0/8 "this host" */
            || (ip >> 24) == 10     /* 10.0.0.0/8 */
            || (ip >> 24) == 127    /* 127.0.0.0/8 loopback */
            || (ip >> 20) == 0xac1  /* 172.16.0.0/12 */
            || (ip >> 16) == 0xc0a8 /* 192.168.0.0/16 */
            || (ip >> 22) == 0x19  /* 100.64.0.0/10 CGNAT */
            || (ip >> 16) == 0xa9fe /* 169.254.0.0/16 link-local/metadata */)
            return CURL_SOCKET_BAD;
    }
    else if (addr->family == AF_INET6)
    {
        const struct sockaddr_in6 *sin6 =
            (const struct sockaddr_in6 *) &addr->addr;
        const uint8_t *b = sin6->sin6_addr.s6_addr;

        /* IPv4-mapped (::ffff:a.b.c.d): check the embedded v4 addr */
        if (b[0] == 0 && b[1] == 0 && b[2] == 0 && b[3] == 0 && b[4] == 0
            && b[5] == 0 && b[6] == 0 && b[7] == 0 && b[8] == 0
            && b[9] == 0 && b[10] == 0xff && b[11] == 0xff)
        {
            const uint32_t ip = ((uint32_t) b[12] << 24)
                | ((uint32_t) b[13] << 16) | ((uint32_t) b[14] << 8) | b[15];
            if ((ip >> 24) == 0 || (ip >> 24) == 10 || (ip >> 24) == 127
                || (ip >> 20) == 0xac1 || (ip >> 16) == 0xc0a8
                || (ip >> 22) == 0x19 || (ip >> 16) == 0xa9fe)
                return CURL_SOCKET_BAD;
            return CURL_SOCKET_BAD; /* mapped: refuse outright */
        }
        /* only global unicast 2000::/3; refuse ::1, ULA fc00::/7,
           link-local fe80::/10 and everything else */
        if ((b[0] & 0xe0) != 0x20)
            return CURL_SOCKET_BAD;
    }
    else
        return CURL_SOCKET_BAD;
    /* curl 8.x: the callback must return a real socket descriptor;
       returning 0 (CURL_SOCKET_OK) fails with "Unsupported protocol" */
    return socket (addr->family, addr->socktype, addr->protocol);
}

/* buf_append — append n bytes to the buffer, growing it if needed.
   Returns 0 on success, -1 when memory is exhausted. */
static int buf_append (struct http_buf *b, const char *bytes, size_t n)
{
    /* Enough room?  If not, double the capacity (with a 256-byte
       floor) until everything fits. */
    if (b->len + n > b->cap)
    {
        size_t new_cap = b->cap > 0 ? b->cap : 256;
        while (new_cap < b->len + n) {
            if (new_cap > (size_t) -1 / 2)
                return -1;   /* would wrap */
            new_cap *= 2;
        }

        char *grown = realloc (b->data, new_cap);
        if (grown == nullptr)
            return -1;
        b->data = grown;
        b->cap = new_cap;
    }

    memcpy (b->data + b->len, bytes, n);
    b->len += n;
    return 0;
}

/* ------------------------------------------------------------------
 * libcurl write callbacks
 * ------------------------------------------------------------------ */

/* Reception callback shared by body and headers: every block
   delivered by libcurl (body bytes, or raw header lines including
   status lines such as "HTTP/1.1 200 OK") is appended to the
   caller's buffer.  Returning 0 would abort the transfer. */
static size_t cb_append (char *ptr, size_t size, size_t nmemb, void *opaque)
{
    struct http_buf *b = opaque;
    size_t n = size * nmemb;

    if (buf_append (b, ptr, n) != 0)
        return 0;               /* abort: libcurl sees a short write */
    return n;
}

/* ------------------------------------------------------------------
 * Header parsing
 * ------------------------------------------------------------------ */

/* header_value — find the value of header NAME in the raw header
   block (a C string of "Name: value" lines).  Comparison of the
   field name is case-insensitive.  Returns the value with its
   leading blanks skipped, or NULL when absent. */
static const char *header_value (const char *headers, const char *name)
{
    if (headers == nullptr)
        return nullptr;

    size_t name_len = strlen (name);
    const char *line = headers;

    while ((line = strstr (line, name)) != nullptr)
    {
        /* The occurrence must start a line and be followed by ":" */
        if ((line == headers || line[-1] == '\n')
            && strncasecmp (line, name, name_len) == 0)
        {
            const char *p = line + name_len;
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p == ':')
            {
                p++;
                while (*p == ' ' || *p == '\t')
                    p++;
                return p;
            }
        }
        line += name_len;
    }
    return nullptr;
}

/* parse_ll — parse a decimal long long, stopping at the first
   character that is not a digit.  Returns false when the digits do
   not fit in a long long: the multiply must never overflow (a header
   value is attacker-controlled input). */
static bool parse_ll (const char *s, long long *out)
{
    if (s == nullptr)
        return false;

    long long v = 0;
    while (*s >= '0' && *s <= '9')
    {
        int d = *s - '0';

        if (v > (LLONG_MAX - d) / 10)
            return false;       /* out of range: refuse, no overflow */
        v = v * 10 + d;
        s++;
    }
    *out = v;
    return true;
}

/*
 * last_status_line — the status line of the LAST response in the
 * header buffer.
 *
 * The header buffer is one byte longer than headers->len because
 * http_get_impl appends the terminating NUL.  With redirects
 * (FOLLOWLOCATION) the buffer holds one block per hop: only the
 * LAST response describes the body we kept, so every header search
 * that must describe the final answer starts here, never at the
 * first hop's (a redirect chain would otherwise leave a stale
 * Content-Range/Content-Length in charge).
 */
static const char *last_status_line (const struct http_buf *headers)
{
    const char *hdrs = headers->data != nullptr ? headers->data : "";
    const char *last = hdrs;

    for (const char *p = strstr (hdrs, "HTTP/"); p != nullptr;
         p = strstr (p + 1, "HTTP/"))
        if (p == hdrs || p[-1] == '\n')
            last = p;

    return last;
}

/*
 * size_total_of — best known size of the whole resource.
 *
 *   - the total of "Content-Range: bytes x-y/TOTAL" is
 *     authoritative (it describes the whole document, not the
 *     slice); "TOTAL" may be "*" (unknown);
 *   - else the Content-Length of the response;
 *   - else the length actually received;
 *   - else -1.
 */
static long long size_total_of (const struct http_buf *headers,
                                size_t body_len)
{
    const char *last = last_status_line (headers);
    const char *cr = header_value (last, "Content-Range");
    long long v;

    if (cr != nullptr)
    {
        /* "bytes start-last/TOTAL": jump to the slash. */
        const char *slash = strchr (cr, '/');
        if (slash != nullptr && slash[1] != '*' && parse_ll (slash + 1, &v)
            && v >= 0)
            return v;
        return -1;
    }

    const char *cl = header_value (last, "Content-Length");
    if (cl != nullptr && parse_ll (cl, &v) && v >= 0)
        return v;

    return body_len > 0 ? (long long) body_len : -1;
}

/* ------------------------------------------------------------------
 * Common request engine
 * ------------------------------------------------------------------ */

/*
 * http_get_impl — perform one request of the given flavor.
 *
 * The out-of-range discipline is that of the public functions: a
 * transport-level failure (DNS, timeout, connection refused) is an
 * errno; an HTTP status, whatever it is, is a success.
 */
static int http_get_impl (enum http_mode mode, const char *url,
                          size_t start, size_t end,
                          struct http_response *out)
{
    CURL *curl = nullptr;
    struct http_buf body = { nullptr, 0, 0 };
    struct http_buf headers = { nullptr, 0, 0 };
    long status = 0;
    long filetime = -1;
    CURLcode rc;
    int err = 0;

    /* Pre-conditions: the caller supplies a URL and a response
       structure that it accepts to see reset. */
    if (url == nullptr || out == nullptr)
        return EINVAL;

    http_response_release (out);
    out->errstr[0] = '\0';

    curl = curl_easy_init ();
    if (curl == nullptr)
        return ENOMEM;

    /* --- Request configuration ---------------------------------- */
    curl_easy_setopt (curl, CURLOPT_URL, url);
    curl_easy_setopt (curl, CURLOPT_WRITEFUNCTION, cb_append);
    curl_easy_setopt (curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt (curl, CURLOPT_HEADERFUNCTION, cb_append);
    curl_easy_setopt (curl, CURLOPT_HEADERDATA, &headers);
    curl_easy_setopt (curl, CURLOPT_USERAGENT, HTTP_USER_AGENT);
    curl_easy_setopt (curl, CURLOPT_NOSIGNAL, 1L);        /* thread-safe  */
    curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 1L);   /* a browser   */
    /* SSRF: only http/https URLs, and the open-socket callback refuses
       internal/loopback destinations on every hop (redirects incl.) */
    curl_easy_setopt (curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt (curl, CURLOPT_OPENSOCKETFUNCTION, ssrf_open_socket);
    curl_easy_setopt (curl, CURLOPT_MAXREDIRS, HTTP_MAX_REDIRECTS);
    curl_easy_setopt (curl, CURLOPT_CONNECTTIMEOUT, HTTP_CONNECT_TIMEOUT_S);
    curl_easy_setopt (curl, CURLOPT_TIMEOUT, HTTP_TOTAL_TIMEOUT_S);
    /* Ask the server for Last-Modified so that CURLINFO_FILETIME has
       something to report (otherwise it always returns -1). */
    curl_easy_setopt (curl, CURLOPT_FILETIME, 1L);
    /* Accept transfer encodings; libcurl decodes them, so the body
       we keep is the decoded, raw payload. */
    curl_easy_setopt (curl, CURLOPT_ACCEPT_ENCODING, "gzip, deflate");
    /* Cap the body in EVERY mode (a server that ignores Range answers
       a ranged GET with the whole document): without this a single
       GET could buffer an unbounded body in memory. */
    curl_easy_setopt (curl, CURLOPT_MAXFILESIZE_LARGE,
                     (curl_off_t) HTTP_MAX_BODY_BYTES);

    if (mode == HTTP_MODE_HEAD)
        curl_easy_setopt (curl, CURLOPT_NOBODY, 1L);
    else if (mode == HTTP_MODE_RANGE)
    {
        /* CURLOPT_RANGE takes "X-Y" WITHOUT the "bytes=" prefix:
           libcurl adds "Range: bytes=X-Y" itself. */
        char range[64];
        if (snprintf (range, sizeof range, "%zu-%zu", start, end)
            >= (int) sizeof range)
        {
            curl_easy_cleanup (curl);
            return ERANGE;               /* window too large to express */
        }
        curl_easy_setopt (curl, CURLOPT_RANGE, range);
    }
    else if (mode == HTTP_MODE_META)
      {
        /* Probe fallback: a 1-byte ranged GET, with the body capped so
           a server ignoring Range cannot make us buffer the resource. */
        curl_easy_setopt (curl, CURLOPT_RANGE, "0-0");
        curl_easy_setopt (curl, CURLOPT_MAXFILESIZE_LARGE,
                         (curl_off_t) (1 << 20));
      }

    /* --- Transfer ----------------------------------------------- */
    rc = curl_easy_perform (curl);
    if (rc != CURLE_OK)
    {
        /* Translate the main libcurl failures into usual errno codes. */
        switch (rc)
        {
        case CURLE_OUT_OF_MEMORY:       err = ENOMEM;      break;
        case CURLE_OPERATION_TIMEDOUT:  err = ETIMEDOUT;   break;
        case CURLE_COULDNT_RESOLVE_HOST:
        case CURLE_COULDNT_CONNECT:     err = EHOSTUNREACH; break;
        case CURLE_RANGE_ERROR:         err = ERANGE;      break;
        case CURLE_FILESIZE_EXCEEDED:
            /* HTTP_MODE_META has its own small cap: reaching it means
               the headers are complete and only the body was too big —
               publish the metadata.  In the other modes the global
               HTTP_MAX_BODY_BYTES cap was reached: the body is too
               large to keep, report an error. */
            if (mode == HTTP_MODE_META)
                rc = CURLE_OK;
            else
                err = EIO;
            break;
        default:                        err = EIO;         break;
        }
        /* Keep the precise libcurl reason: the caller surfaces it in
           the "headers" view when the probe fails. */
        snprintf (out->errstr, sizeof out->errstr, "%s",
                  curl_easy_strerror (rc));
        goto leave;
    }

    curl_easy_getinfo (curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo (curl, CURLINFO_FILETIME, &filetime);

    /* A 4xx or 5xx status is NOT a transport error: the body (an
       error page, a JSON message...) remains exploitable by the
       client.  httpfs therefore exposes the response as-is. */

    /* --- Publish the result -------------------------------------- */
    /* The header block must become a valid C string. */
    if (headers.len == 0 || buf_append (&headers, "\0", 1) != 0)
    {
        err = ENOMEM;
        goto leave;
    }

    /* A 206 answer must describe the window we asked for: caching a
       block received under a different Content-Range would serve
       misplaced bytes (Range abuse from the server side).  The
       Content-Range is searched from the LAST status line: with a
       redirect chain the first hop's headers are stale. */
    if (status == 206 && (mode == HTTP_MODE_RANGE || mode == HTTP_MODE_META))
      {
        const char *cr = header_value (last_status_line (&headers),
                                       "Content-Range");
        long long got = -1;

        if (cr == nullptr || strncasecmp (cr, "bytes ", 6) != 0
            || ! parse_ll (cr + 6, &got) || got != (long long) start)
          {
            snprintf (out->errstr, sizeof out->errstr,
                      "206 Content-Range does not match the requested range");
            err = EIO;
            goto leave;
          }

        /* ... and the body must not be much larger than the window we
           asked for: a 206 delivering far more than [start, end] means
           the server ignored the range while claiming 206, and caching
           such a body would let one response blow the caller's block
           budget.  (HTTP_MODE_META is exempt: its body is already
           capped by CURLOPT_MAXFILESIZE_LARGE, and a range-ignoring
           server must still yield its metadata through the probe.) */
        if (mode == HTTP_MODE_RANGE && end >= start
            && body.len > (end - start + 1) + HTTP_RANGE_BODY_SLACK)
          {
            snprintf (out->errstr, sizeof out->errstr,
                      "206 body much larger than the requested range");
            err = EIO;
            goto leave;
          }
      }

    out->body = body.data;
    out->body_len = body.len;
    out->headers = headers.data;
    out->status = status;
    out->size_total = size_total_of (&headers, body.len);
    out->filetime = filetime;
    body.data = nullptr;      /* ownership transferred to *out */
    headers.data = nullptr;
    err = 0;

leave:
    curl_easy_cleanup (curl);
    free (body.data);
    free (headers.data);
    return err;
}

/* ------------------------------------------------------------------
 * Public functions
 * ------------------------------------------------------------------ */

void http_response_release (struct http_response *r)
{
    if (r == nullptr)
        return;
    free (r->body);
    free (r->headers);
    r->body = nullptr;
    r->headers = nullptr;
    r->body_len = 0;
    r->status = 0;
    r->size_total = -1;
    r->filetime = -1;
    r->errstr[0] = '\0';
}

int http_head (const char *url, struct http_response *out)
{
    return http_get_impl (HTTP_MODE_HEAD, url, 0, 0, out);
}

/* http_probe — metadata probe with a GET fallback.  Some servers (the
 * Hugging Face Xet bridge behind /resolve/, signed CDN URLs) answer
 * 403/405 to HEAD, and a HEAD can also die on a redirect hop.  HEAD
 * first; on transport failure or a 403/405/501 answer, retry with a
 * 1-byte ranged GET (HTTP_MODE_META), which still yields the status,
 * the headers and Content-Range/Last-Modified. */
int
http_probe (const char *url, struct http_response *out)
{
    int err = http_head (url, out);
    if (err == 0 && out->status != 403 && out->status != 405
        && out->status != 501)
        return err;
    /* http_get_impl releases *out at entry: the alternate response must
       start zeroed, never as a wild struct (double free). */
    struct http_response alt;
    memset (&alt, 0, sizeof alt);
    int e2 = http_get_impl (HTTP_MODE_META, url, 0, 0, &alt);
    if (e2 == 0 && alt.status >= 200 && alt.status < 400)
      {
        http_response_release (out);
        *out = alt;
        return 0;
      }
    http_response_release (&alt);
    return err != 0 ? err : EIO;
}

int http_fetch (const char *url, struct http_response *out)
{
    return http_get_impl (HTTP_MODE_GET, url, 0, 0, out);
}

int http_fetch_range (const char *url, size_t start, size_t end,
                      struct http_response *out)
{
    return http_get_impl (HTTP_MODE_RANGE, url, start, end, out);
}

/* ------------------------------------------------------------------
 * URL construction
 * ------------------------------------------------------------------ */

/* byte_needs_encoding — true when c must be percent-encoded.
   RFC 3986 keeps letters, digits, "-", ".", "_" and "~" verbatim. */
static bool byte_needs_encoding (unsigned char c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        return false;
    if (c >= '0' && c <= '9')
        return false;
    return c != '-' && c != '.' && c != '_' && c != '~';
}

char *http_url_join (const char *base, const char *segment)
{
    if (base == nullptr || segment == nullptr)
        return nullptr;

    size_t base_len = strlen (base);
    size_t seg_len = strlen (segment);

    /* Worst encoding case: every byte becomes three ("%XX"), plus
       the possible separator and the final NUL byte.  Refuse a
       segment so large that seg_len * 3 would overflow size_t and
       undersize the allocation. */
    if (seg_len > ((size_t) -1 - base_len - 2) / 3)
        return nullptr;
    size_t size = base_len + seg_len * 3 + 2;
    char *url = malloc (size);
    if (url == nullptr)
        return nullptr;

    size_t i = 0;

    /* Copy the base; add " / " only if it does not already end
       with one. */
    memcpy (url, base, base_len);
    i = base_len;
    if (base_len == 0 || base[base_len - 1] != '/')
        url[i++] = '/';

    /* Copy the segment, encoding bytes as needed. */
    for (size_t j = 0; j < seg_len; j++)
    {
        unsigned char c = (unsigned char) segment[j];
        if (! byte_needs_encoding (c))
            url[i++] = (char) c;
        else
        {
            static const char hex_digits[] = "0123456789ABCDEF";
            url[i++] = '%';
            url[i++] = hex_digits[c >> 4];
            url[i++] = hex_digits[c & 0x0F];
        }
    }

    url[i] = '\0';
    return url;
}
