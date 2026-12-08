/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* api-trivfs-hooks.c — phase E4: the gnuai-api-translator node (/api)
 * on GNU/Hurd.  Modelled on neuron-translator's trivfs-hooks.c:
 *   - one WRITE to the node = one complete HTTP request in wire
 *     format ("POST /run HTTP/1.1\r\nContent-Length: N\r\n\r\n{...}");
 *     the request is routed by api-core onto /orchestrate or /db;
 *   - the READ returns the full HTTP response built by api-core.
 * So the API contracts are identical over the file protocol and over
 * TCP: same request bytes in, same response bytes out. */

#include "api-core.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef ON_HURD
/* mach_host.h (pulled in by mach.h below) uses processor_name_array_t
   before mach/port.h gets a chance to define it: declare it first. */
#include <mach/port.h>
typedef mach_port_t *processor_name_array_t;
#include <hurd/trivfs.h>
#include <hurd/fsys.h>
#include <hurd/hurd_types.h>
#include <pthread.h>
#include <sys/mman.h>
#include <hurd.h>

/* The nodes we forward to, set by --orchestrate/--db in main-hurd. */
char api_orch_node[512] = "/orchestrate";
char api_db_node[512] = "/db";

char *fs_help = "GNU AI HTTP/JSON API translator (/api)\n"
                "Usage: settrans -a <node> gnuai-api-translator "
                "[--orchestrate /orchestrate] [--db /db]";

int trivfs_fstype = FSTYPE_MISC;
int trivfs_fsid = 0;
int trivfs_support_read = 1;
int trivfs_support_write = 1;
int trivfs_support_exec = 0;
int trivfs_allow_open = O_READ | O_WRITE;

struct peropen_data
{
    loff_t file_pointer;
    char *snapshot;                 /* this open's HTTP response copy */
    size_t snapshot_length;
};

/* Last response served, shared by all opens: the trivfs demuxer is
 * single-threaded (ports_manage_port_operations_one_thread), so the
 * global needs no lock.  A fresh read with no write on this open sees
 * the last answer, like the other GNU AI nodes. */
static char *g_last_response;
static size_t g_last_response_len;

static error_t
peropen_create (struct trivfs_peropen *po)
{
    po->hook = calloc (1, sizeof (struct peropen_data));
    return po->hook != NULL ? 0 : ENOMEM;
}

static void
peropen_destroy (struct trivfs_peropen *po)
{
    struct peropen_data *pod = po->hook;
    if (pod)
      {
        free (pod->snapshot);
        free (pod);
      }
    po->hook = NULL;
}

static void __attribute__((constructor))
translator_init (void)
{
    trivfs_peropen_create_hook = peropen_create;
    trivfs_peropen_destroy_hook = peropen_destroy;
}

static error_t
ensure_snapshot (struct peropen_data *pod)
{
    if (pod->snapshot)
        return 0;
    /* a fresh open sees the last response served, if any */
    if (g_last_response != NULL)
      {
        pod->snapshot = malloc (g_last_response_len + 1);
        if (pod->snapshot == NULL)
            return ENOMEM;
        memcpy (pod->snapshot, g_last_response, g_last_response_len + 1);
        pod->snapshot_length = g_last_response_len;
        return 0;
      }
    /* no request yet: a 200 health answer so the node is never empty */
    static const char health[] =
        "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
        "Content-Length: 17\r\nConnection: close\r\n\r\n"
        "{\"status\": \"ok\"}";
    pod->snapshot = malloc (sizeof health);
    if (pod->snapshot == NULL)
        return ENOMEM;
    memcpy (pod->snapshot, health, sizeof health);
    pod->snapshot_length = sizeof health - 1;
    return 0;
}

void
trivfs_modify_stat (struct trivfs_protid *cred, io_statbuf_t *st)
{
    st->st_mode &= ~((mode_t) S_IFMT);
    st->st_mode |= S_IFREG;
    struct peropen_data *pod = cred ? cred->po->hook : NULL;
    st->st_size = pod && !ensure_snapshot (pod)
                  ? (loff_t) pod->snapshot_length : 0;
}

error_t
trivfs_goaway (struct trivfs_control *cntl, int flags)
{
    (void) cntl;
    (void) flags;
    exit (0);
}

kern_return_t
trivfs_S_io_read (struct trivfs_protid *cred, mach_port_t reply,
                 mach_msg_type_name_t replytype, data_t *data,
                 mach_msg_type_number_t *datalen, loff_t offs,
                 vm_size_t amount)
{
    (void) reply;
    (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    if (!(cred->po->openmodes & O_READ))
        return EBADF;
    struct peropen_data *pod = cred->po->hook;
    error_t error = ensure_snapshot (pod);
    if (error)
        return error;
    loff_t position = offs == -1 ? pod->file_pointer : offs;
    if (position < 0)
        return EINVAL;
    if ((uintmax_t) position >= pod->snapshot_length || amount == 0)
      {
        *datalen = 0;
        return 0;
      }
    if (amount > (vm_size_t) (pod->snapshot_length - (size_t) position))
        amount = (vm_size_t) (pod->snapshot_length - (size_t) position);
    if (*datalen < amount)
      {
        *data = mmap (0, amount, PROT_READ | PROT_WRITE,
                      MAP_ANON | MAP_PRIVATE, -1, 0);
        if (*data == MAP_FAILED)
            return ENOMEM;
      }
    memcpy (*data, pod->snapshot + position, amount);
    *datalen = (mach_msg_type_number_t) amount;
    if (offs == -1)
        pod->file_pointer = position + (loff_t) amount;
    return 0;
}

kern_return_t
trivfs_S_io_readable (struct trivfs_protid *cred, mach_port_t reply,
                     mach_msg_type_name_t replytype, vm_size_t *amount)
{
    (void) reply;
    (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    if (!(cred->po->openmodes & O_READ))
        return EBADF;
    struct peropen_data *pod = cred->po->hook;
    error_t error = ensure_snapshot (pod);
    if (error)
        return error;
    *amount = (uintmax_t) pod->file_pointer < pod->snapshot_length
              ? pod->snapshot_length - (size_t) pod->file_pointer : 0;
    return 0;
}

kern_return_t
trivfs_S_io_write (struct trivfs_protid *cred, mach_port_t reply,
                  mach_msg_type_name_t replytype, const_data_t data,
                  mach_msg_type_number_t datalen, loff_t offs,
                  vm_size_t *amt)
{
    (void) reply;
    (void) replytype;
    (void) offs;
    if (cred == NULL)
        return EOPNOTSUPP;
    if (!(cred->po->openmodes & O_WRITE))
        return EBADF;
    if (datalen == 0 || datalen > API_REQ_MAX)
      {
        *amt = 0;
        return datalen > API_REQ_MAX ? EMSGSIZE : 0;
      }

    struct peropen_data *pod = cred->po->hook;
    if (pod == NULL)
      {
        *amt = 0;
        return EIO;
      }
    char *req = malloc (datalen + 1);
    char *resp = malloc (API_REQ_MAX + 512);
    if (req == NULL || resp == NULL)
      {
        free (req);
        free (resp);
        *amt = 0;
        return ENOMEM;
      }
    memcpy (req, data, datalen);
    req[datalen] = '\0';

    char method[16], path[512];
    const char *body;
    size_t body_len;
    size_t rlen = 0;

    int prc = api_parse_request (req, datalen, method, sizeof method,
                                 path, sizeof path, &body, &body_len);

    if (prc == 0)
      rlen = api_handle (method, path, body, body_len,
                         api_orch_node, api_db_node, resp,
                         API_REQ_MAX + 512);
    else
      {
        static const char bad[] =
            "HTTP/1.1 400 Bad Request\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\n{}";
        static const char r413[] =
            "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\n{}";
        const char *msg = prc == -2 ? r413 : bad;
        size_t ml = prc == -2 ? sizeof r413 - 1 : sizeof bad - 1;

        if (API_REQ_MAX + 512 >= ml)
          {
            memcpy (resp, msg, ml);
            rlen = ml;
          }
      }
    free (req);

    free (pod->snapshot);
    pod->snapshot = resp;
    pod->snapshot_length = rlen;
    pod->file_pointer = 0;
    /* publish as the last response for fresh opens */
    free (g_last_response);
    g_last_response = malloc (rlen + 1);
    if (g_last_response != NULL)
      {
        memcpy (g_last_response, resp, rlen);
        g_last_response[rlen] = '\0';
        g_last_response_len = rlen;
      }
    *amt = datalen;
    return 0;
}

/* Truncate: accept and do nothing, the node has no fixed-size storage
 * (libtrivfs asserts on the default when trivfs_support_write is set). */
kern_return_t
trivfs_S_file_set_size (struct trivfs_protid *cred, mach_port_t reply,
                        mach_msg_type_name_t replytype, loff_t size)
{
    (void) reply;
    (void) replytype;
    (void) size;
    if (cred == NULL)
        return EOPNOTSUPP;
    return 0;
}

kern_return_t
trivfs_S_io_seek (struct trivfs_protid *cred, mach_port_t reply,
                  mach_msg_type_name_t replytype, loff_t offs,
                  int whence, loff_t *newoff)
{
    (void) reply;
    (void) replytype;
    if (cred == NULL)
        return EOPNOTSUPP;
    struct peropen_data *pod = cred->po->hook;
    if (pod == NULL)
        return EOPNOTSUPP;
    loff_t base = 0;

    switch (whence)
      {
      case SEEK_SET:
        break;
      case SEEK_CUR:
        base = pod->file_pointer;
        break;
      case SEEK_END:
        {
          error_t error = ensure_snapshot (pod);
          if (error)
            return error;
          base = (loff_t) pod->snapshot_length;
        }
        break;
      default:
        return EINVAL;
      }
    if (offs > INT64_MAX - base || offs < -base)
        return EINVAL;
    offs += base;
    if (offs == 0)
      {
        /* rewind: drop the snapshot so the next read rebuilds it */
        free (pod->snapshot);
        pod->snapshot = NULL;
        pod->snapshot_length = 0;
      }
    pod->file_pointer = offs;
    *newoff = offs;
    return 0;
}

#else /* !ON_HURD — verification build placeholder */
int api_trivfs_hooks_dummy;
#endif
