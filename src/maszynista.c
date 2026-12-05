/*
 * maszynista.c - maszynista - prowadzi jeden pociąg: wpuszcza pasażerów z ważnym biletem,
 * pilnuje limitów P i R, odjeżdża co T i wraca po czasie Ti. Argument: numer pociągu.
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
    const char *id = argc > 1 ? argv[1] : "?";

    log_init(LOG_MAIN_FILE, "maszynista", COLOR_BLUE);
    ipc_attach(&ipc);
    log_msg("start (nr %s)", id);
    log_msg("koniec (nr %s)", id);
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
