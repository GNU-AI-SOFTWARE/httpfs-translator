/* SPDX-License-Identifier: GPL-3.0-or-later */
/* SPDX-FileCopyrightText: 2026 Claire Marie Coralie Énée <claire@gnu-ai.org> */

/* api-main-hurd.c — entry point of gnuai-api-translator on GNU/Hurd:
 * the /api node (see api-trivfs-hooks.c).  Canonical trivfs startup,
 * same as the other GNU AI translators. */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif
#include <errno.h>
#include <pthread.h>
#include <mach/port.h>
typedef mach_port_t *processor_name_array_t;
#include <hurd.h>
#include <hurd/ports.h>
#include <hurd/trivfs.h>
#include <hurd/fsys.h>
#include <argp.h>
#include <error.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern char api_orch_node[512];
extern char api_db_node[512];

struct trivfs_control *fsys;

const char *argp_program_version = "gnuai-api-translator (GNU AI) " VERSION;
const char *argp_program_bug_address = "<claire@gnu-ai.org>";
static char doc[] =
    "GNU/Hurd HTTP/JSON API translator: write one HTTP request to the "
    "node, read the HTTP response (routes onto /orchestrate and /db).";

static void
print_version_hook (FILE *stream, struct argp_state *state)
{
  (void) state;
  fprintf (stream, "%s\n", argp_program_version);
  fprintf (stream, "License GPLv3+: GNU GPL version 3 or later"
           " <https://gnu.org/licenses/gpl.html>.\n");
}

void (*argp_program_version_hook) (FILE *, struct argp_state *)
    = print_version_hook;

static struct argp_option options[] = {
  {"orchestrate", 'o', "PATH", 0, "the /orchestrate node (default /orchestrate)", 0},
  {"db", 'd', "PATH", 0, "the /db node (default /db)", 0},
  {"help", 'h', 0, 0, "display this help and exit", 0},
  { 0 }
};

static error_t
parse_opt (int key, char *arg, struct argp_state *state)
{
  switch (key)
    {
    case 'o':
      if (strlen (arg) >= sizeof api_orch_node)
        argp_error (state, "orchestrate path too long");
      strcpy (api_orch_node, arg);
      break;
    case 'd':
      if (strlen (arg) >= sizeof api_db_node)
        argp_error (state, "db path too long");
      strcpy (api_db_node, arg);
      break;
    case 'h':
      argp_state_help (state, stdout, ARGP_HELP_STD_HELP);
      exit (EXIT_SUCCESS);
    case ARGP_KEY_SUCCESS:
      break;
    default:
      return ARGP_ERR_UNKNOWN;
    }
  return 0;
}

static struct argp argp = { options, parse_opt, 0, doc, 0, 0, 0 };

int
main (int argc, char *argv[])
{
  error_t err;
  mach_port_t bootstrap;

  argp_parse (&argp, argc, argv, 0, 0, 0);

  task_get_bootstrap_port (mach_task_self (), &bootstrap);
  if (bootstrap == MACH_PORT_NULL)
    error (1, 0, "Must be started as a translator");

  err = trivfs_startup (bootstrap, 0, 0, 0, 0, 0, &fsys);
  mach_port_deallocate (mach_task_self (), bootstrap);
  if (err)
    error (3, err, "Contacting parent failed");

  ports_manage_port_operations_one_thread (fsys->pi.bucket,
                                            trivfs_demuxer, 0);
  return 0;
}
