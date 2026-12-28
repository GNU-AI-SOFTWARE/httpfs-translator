# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org>

# The C23 flag is detected by configure; the transport layer
# (src/http.c) is compiled in the same mode as the translator.
AM_CFLAGS = $(C23_CFLAGS) -D_POSIX_C_SOURCE=200112L -Wall -Wextra \
            $(CURL_CFLAGS)

# test_url does not touch the network: it checks URL construction
# (http_url_join) and is therefore always built.
check_PROGRAMS = test_url
test_url_SOURCES = test_url.c $(top_srcdir)/src/http.c
test_url_CPPFLAGS = -I$(top_srcdir)/src
test_url_LDADD = $(CURL_LIBS)

# Phase 3: the parsers are pure POSIX C23 — no dependencies,
# no network, no Hurd machine: the suites run everywhere.
check_PROGRAMS += test_json test_html test_csv

test_json_SOURCES = test_json.c $(top_srcdir)/src/doc.c $(top_srcdir)/src/json.c
test_json_CPPFLAGS = -I$(top_srcdir)/src

test_html_SOURCES = test_html.c $(top_srcdir)/src/doc.c $(top_srcdir)/src/html.c
test_html_CPPFLAGS = -I$(top_srcdir)/src

test_csv_SOURCES = test_csv.c $(top_srcdir)/src/doc.c $(top_srcdir)/src/csv.c
test_csv_CPPFLAGS = -I$(top_srcdir)/src

if HAVE_MHD

AM_CFLAGS += $(MHD_CFLAGS)

check_LIBRARIES = libtestharness.a
libtestharness_a_SOURCES = test_helpers.c test_helpers.h

check_PROGRAMS += test_full_stream test_range test_ranged_reads

test_full_stream_SOURCES = test_full_stream.c
test_full_stream_LDADD = libtestharness.a $(MHD_LIBS) $(CURL_LIBS)

test_range_SOURCES = test_range.c
test_range_LDADD = libtestharness.a $(MHD_LIBS) $(CURL_LIBS)

test_ranged_reads_SOURCES = test_ranged_reads.c $(top_srcdir)/src/http.c
test_ranged_reads_CPPFLAGS = -I$(top_srcdir)/src
test_ranged_reads_LDADD = libtestharness.a $(MHD_LIBS) $(CURL_LIBS)

endif

TESTS = test_cli.sh test_api.sh test_api_node.sh test_api_e2e.sh test_security_api.sh test_security_advanced.sh $(check_PROGRAMS)
EXTRA_DIST = test_cli.sh test_api.sh test_api_node.sh test_api_e2e.sh test_security_api.sh test_security_advanced.sh
