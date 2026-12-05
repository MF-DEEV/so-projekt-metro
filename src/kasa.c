/*
 * kasa.c - kasa - stanowisko kasowe: sprzedaje bilety na kierunek A lub B
 * i rejestruje PID każdej osoby wchodzącej na dworzec. Argument: numer stanowiska.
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

    log_init(LOG_MAIN_FILE, "kasa", COLOR_GREEN);
    ipc_attach(&ipc);
    log_msg("start (nr %s)", id);
    log_msg("koniec (nr %s)", id);
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
