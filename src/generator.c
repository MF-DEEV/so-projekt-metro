/*
 * generator.c - generator - tworzy procesy pasażerów w losowych momentach, pilnując
 * limitu procesów użytkownika.
 *
 * Etap 2: szkielet procesu dołączony do struktur IPC utworzonych przez metro.
 */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"

#include <stdlib.h>

int main(int argc, char *argv[])
{
    ipc_t ipc;
    (void)argc;
    (void)argv;

    log_init(LOG_MAIN_FILE, "generator", COLOR_MAGENTA);
    ipc_attach(&ipc);
    log_msg("start");
    log_msg("koniec");
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
