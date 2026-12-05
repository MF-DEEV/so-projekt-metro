/*
 * zawiadowca.c - zawiadowca - ogłasza kierunek pociągu i obsługuje polecenia
 * SIGUSR1 (odjazd niepełnego pociągu) oraz SIGUSR2 (zamknięcie dworca).
 *
 * Etap 2: szkielet procesu dołączony do struktur IPC utworzonych przez metro.
 */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"

#include <stdlib.h>
#include <unistd.h>

int main(int argc, char *argv[])
{
    ipc_t ipc;
    (void)argc;
    (void)argv;

    log_init(LOG_MAIN_FILE, "zawiadowca", COLOR_YELLOW);
    ipc_attach(&ipc);
    log_msg("start");

    /* PID zawiadowcy w stanie peronu - pod niego trafiają polecenia kill -USR1/-USR2 */
    if (ipc_sem_wait(&ipc, SEM_STATE) == 0) {
        ipc.station->dispatcher_pid = getpid();
        ipc_sem_post(&ipc, SEM_STATE);
    }

    /* Kończąc pracę, usuwamy swój PID, żeby nikt nie wysłał sygnału do obcego procesu */
    if (ipc_sem_wait(&ipc, SEM_STATE) == 0) {
        ipc.station->dispatcher_pid = 0;
        ipc_sem_post(&ipc, SEM_STATE);
    }
    log_msg("koniec");
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
