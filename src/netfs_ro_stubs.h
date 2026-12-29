/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/*
 * netfs_ro_stubs.h — the read-only libnetfs tail shared by every
 * translator of this stack (netfs.c of httpfs, parserfs.c of the
 * html/json/csv/tsv chain): a read-only filesystem, so every
 * modification attempt is refused with EROFS.
 *
 * These are libnetfs callbacks with external linkage: include this
 * header in exactly ONE translation unit per program (netfs.c and
 * parserfs.c are never linked together).
 */
#ifndef HTTPFS_NETFS_RO_STUBS_H
#define HTTPFS_NETFS_RO_STUBS_H

#include <pthread.h>
#include <string.h>
#include <hurd/netfs.h>

error_t netfs_attempt_write (struct iouser *cred, struct node *np,
                             loff_t offset, size_t *len, const void *data)
{ (void) cred; (void) np; (void) offset; (void) len; (void) data;
  return EROFS; }

error_t netfs_attempt_set_size (struct iouser *cred, struct node *np,
                                loff_t size)
{ (void) cred; (void) np; (void) size; return EROFS; }

error_t netfs_attempt_chown (struct iouser *cred, struct node *np,
                             uid_t uid, gid_t gid)
{ (void) cred; (void) np; (void) uid; (void) gid; return EROFS; }

error_t netfs_attempt_chauthor (struct iouser *cred, struct node *np,
                                uid_t author)
{ (void) cred; (void) np; (void) author; return EROFS; }

error_t netfs_attempt_chmod (struct iouser *cred, struct node *np, mode_t mode)
{ (void) cred; (void) np; (void) mode; return EROFS; }

error_t netfs_attempt_chflags (struct iouser *cred, struct node *np, int flags)
{ (void) cred; (void) np; (void) flags; return EROFS; }

error_t netfs_attempt_utimes (struct iouser *cred, struct node *np,
                              struct timespec *atime, struct timespec *mtime)
{ (void) cred; (void) np; (void) atime; (void) mtime; return EROFS; }

error_t netfs_attempt_unlink (struct iouser *user, struct node *dir,
                              const char *name)
{ (void) user; (void) dir; (void) name; return EROFS; }

error_t netfs_attempt_rmdir (struct iouser *user, struct node *dir,
                             const char *name)
{ (void) user; (void) dir; (void) name; return EROFS; }

error_t netfs_attempt_mkdir (struct iouser *user, struct node *dir,
                             const char *name, mode_t mode)
{ (void) user; (void) dir; (void) name; (void) mode; return EROFS; }

error_t netfs_attempt_rename (struct iouser *user, struct node *fromdir,
                              const char *fromname, struct node *todir,
                              const char *toname, int excl)
{ (void) user; (void) fromdir; (void) fromname; (void) todir;
  (void) toname; (void) excl; return EROFS; }

error_t netfs_attempt_link (struct iouser *user, struct node *dir,
                            struct node *file, const char *name, int excl)
{ (void) user; (void) dir; (void) file; (void) name; (void) excl;
  return EROFS; }

error_t netfs_attempt_mkfile (struct iouser *user, struct node *dir,
                              mode_t mode, struct node **np)
{ *np = nullptr; pthread_mutex_unlock (&dir->lock); (void) user; (void) mode;
  return EROFS; }

error_t netfs_attempt_create_file (struct iouser *user, struct node *dir,
                                   const char *name, mode_t mode,
                                   struct node **np)
{ *np = nullptr; pthread_mutex_unlock (&dir->lock);
  (void) user; (void) name; (void) mode; return EROFS; }

error_t netfs_attempt_mksymlink (struct iouser *cred, struct node *np,
                                 const char *name)
{ (void) cred; (void) np; (void) name; return EROFS; }

error_t netfs_attempt_mkdev (struct iouser *cred, struct node *np,
                             mode_t type, dev_t indexes)
{ (void) cred; (void) np; (void) type; (void) indexes; return EROFS; }

error_t netfs_attempt_readlink (struct iouser *user, struct node *np, char *buf)
{ (void) user; (void) np; (void) buf; return EINVAL; }

error_t netfs_attempt_statfs (struct iouser *cred, struct node *np,
                              fsys_statfsbuf_t *st)
{ (void) cred; (void) np; memset (st, 0, sizeof *st); return 0; }

error_t netfs_attempt_sync (struct iouser *cred, struct node *np, int wait)
{ (void) cred; (void) np; (void) wait; return 0; }

error_t netfs_attempt_syncfs (struct iouser *cred, int wait)
{ (void) cred; (void) wait; return 0; }

#endif /* HTTPFS_NETFS_RO_STUBS_H */
