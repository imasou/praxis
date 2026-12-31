/* SPDX-License-Identifier: GPL-3.0-or-later */

/* The questions of install.sh.  Asks them in a menu, or reads the answers from
   files, and writes the results for install.sh to a directory.  It erases no disk;
   only the partition editor that it can start changes one.  Usage:

     menu DIRECTORY [OPTION...]

     --answers=FILE       start from the answers in FILE
     --credentials=FILE   start from the passwords in FILE
     --unattended         ask nothing; fail if an answer is missing

   DIRECTORY receives settings.scm, plan.sh, passphrase, shadow and, if Wi-Fi is
   used, wifi.nmconnection.  Exits with 0 to install, 1 to quit, and 2 on an
   error. */

#include "menu.h"

#include <getopt.h>
#include <locale.h>
#include <signal.h>
#include <unistd.h>

int main(int count, char **arguments)
{
    static const struct option options[] = {
        { "answers", required_argument, NULL, 'a' },
        { "credentials", required_argument, NULL, 'c' },
        { "unattended", no_argument, NULL, 'u' },
        { 0 }
    };
    const char *answers_file = NULL, *credentials_file = NULL, *problem = NULL;
    bool unattended = false;

    for (int option; (option = getopt_long(count, arguments, "", options, NULL)) >= 0;)
        switch (option) {
        case 'a': answers_file = optarg; break;
        case 'c': credentials_file = optarg; break;
        case 'u': unattended = true; break;
        default: return 2;
        }
    if (optind != count - 1)
        fail("expected one directory for the results");

    setlocale(LC_CTYPE, "C.UTF-8");
    signal(SIGPIPE, SIG_IGN);
    offline = !access(root_file("/etc/praxis-offline"), F_OK);
    set_defaults();
    if ((answers_file && (problem = load_answers(answers_file)))
        || (credentials_file && (problem = load_credentials(credentials_file))))
        fail("%s", problem);

    if (unattended) {
        List found = problems();
        for (int i = 0; i < found.count; i++)
            fprintf(stderr, "error: %s\n", found.at[i]);
        if (found.count)
            return 2;
    } else {
        open_terminal();
        bool install = main_menu();
        close_terminal();
        if (!install)
            return 1;
    }
    if ((problem = write_results(arguments[optind])))
        fail("%s", problem);
    return 0;
}
