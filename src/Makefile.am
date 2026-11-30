# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Ivanenka <claire@gnu-ai.org>

# The five translators are netfs servers: they link -lnetfs and the
# Mach headers, so they are built only on GNU/Hurd (ON_HURD, set by
# configure.ac).  On any other host the tree builds only its test
# suite (the parsers and the URL layer are pure C23/POSIX + libcurl).
# Phase E4: the HTTP/JSON API is pure POSIX sockets — built on every
# host (it must also run inside the Hurd VM as a plain process).
bin_PROGRAMS = gnuai-api
gnuai_api_SOURCES = gnuai-api.c

if ON_HURD
bin_PROGRAMS += httpfs htmlfs jsonfs csvfs tsvfs

# --- Phase 1-2: the transport translator -----------------------------

httpfs_SOURCES = \
    http.c \
    http.h \
    httpfs.c \
    httpfs.h \
    netfs.c \
    netfs_internal.h \
    util.c \
    blocks.c \
    cache.c \
    options.c \
    options.h

# --- Phase 3: the parser chain ----------------------------------------
#
# Every parser turns a document into the portable doc tree
# (doc.c); parserfs.c is the one libnetfs server shared by the
# four parser translators; csvfs and tsvfs are the same program
# (csvfs.c sniffs its name to pick the default delimiter).

PARSERFS_SOURCES = \
    doc.c \
    doc.h \
    options.c \
    options.h \
    parserfs.c \
    parserfs.h

htmlfs_SOURCES = $(PARSERFS_SOURCES) html.c html.h htmlfs.c
jsonfs_SOURCES = $(PARSERFS_SOURCES) json.c json.h jsonfs.c
csvfs_SOURCES  = $(PARSERFS_SOURCES) csv.c csv.h csvfs.c
tsvfs_SOURCES  = $(PARSERFS_SOURCES) csv.c csv.h csvfs.c

AM_CPPFLAGS = -I$(top_srcdir) $(CURL_CFLAGS)
AM_CFLAGS = $(C23_CFLAGS) -Wall -Wextra

# The transport needs libcurl; the parsers need nothing but the
# tree and the C library (the zero-dependency policy of
# CONTEXT.md), and the server needs the usual Hurd libraries.
httpfs_LDADD = $(CURL_LIBS) -lnetfs -lihash -liohelp -lmachuser -lpthread

PARSERFS_LDADD = -lnetfs -lihash -liohelp -lmachuser -lpthread
htmlfs_LDADD = $(PARSERFS_LDADD)
jsonfs_LDADD = $(PARSERFS_LDADD)
csvfs_LDADD = $(PARSERFS_LDADD)
tsvfs_LDADD = $(PARSERFS_LDADD)
endif
