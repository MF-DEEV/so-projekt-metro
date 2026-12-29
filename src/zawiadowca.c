/* zawiadowca.c - ogłasza kierunek pociągu przed wjazdem, przyjmuje polecenia SIGUSR1 i SIGUSR2 */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

/* Blokuje sygnały, które zawiadowca odbiera sam przez sigwaitinfo */
static void block_signals(sigset_t *set)
{
    CHECK(sigemptyset(set), "sigemptyset");
    CHECK(sigaddset(set, SIG_PLATFORM), "sigaddset");
    CHECK(sigaddset(set, SIGUSR1), "sigaddset");
    CHECK(sigaddset(set, SIGUSR2), "sigaddset");
    CHECK(sigprocmask(SIG_BLOCK, set, NULL), "sigprocmask");
}

/* Podaje swój PID w stanie peronu; -1 gdy IPC zniknęło */
static int register_dispatcher(const ipc_t *ipc)
{
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    ipc->station->dispatcher_pid = getpid();
    ipc_sem_post(ipc, SEM_STATE);
    return 0;
}

/* Ogłasza nadjeżdżający pociąg; false, gdy pociągi skończyły pracę albo IPC zniknęło */
static bool check_platform(const ipc_t *ipc)
{
    station_t *st = ipc->station;
    direction_t direction;
    int train;
    bool done;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return false;
    train = st->arriving_id;
    direction = st->arriving_dir;
    st->arriving_id = 0;
    done = st->trains_done;
    if (done) st->dispatcher_pid = 0;
    ipc_sem_post(ipc, SEM_STATE);

    if (train > 0) {
        log_msg("uwaga, nadjeżdża pociąg %d, odjedzie w kierunku %c", train, 'A' + direction);
        ipc_sem_post(ipc, SEM_ANNOUNCED);
    }
    return !done;
}

/* Sygnał 1: pociąg stojący na stacji odjeżdża od razu, nawet niepełny */
static void order_departure(const ipc_t *ipc)
{
    station_t *st = ipc->station;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return;
    if (st->train_present) {
        log_msg("sygnał 1: pociąg %d ma odjechać od razu", st->train_id);
        st->depart_now = true;
        ipc_sem_post(ipc, SEM_TICKETS);   /* budzi maszynistę czekającego na bilety */
    } else {
        log_msg("sygnał 1: na stacji nie ma pociągu, polecenie pominięte");
    }
    ipc_sem_post(ipc, SEM_STATE);
}

/* Sygnał 2: zamyka dworzec i wypuszcza wszystkich, którzy czekają na pociąg */
static void close_station(const ipc_t *ipc)
{
    station_t *st = ipc->station;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return;
    if (!st->closed) {
        st->closed = true;
        log_msg("sygnał 2: dworzec zamknięty, nikt więcej nie wsiada");
        for (int dir = DIR_A; dir <= DIR_B; dir++) {
            ipc_sem_set(ipc, SEM_SEATS + dir, SEATS_RELEASE_ALL);
            ipc_sem_set(ipc, SEM_BIKES + dir, SEATS_RELEASE_ALL);
        }
        if (st->train_present) ipc_sem_post(ipc, SEM_TICKETS);
    }
    ipc_sem_post(ipc, SEM_STATE);
}

int main(void)
{
    ipc_t ipc;
    sigset_t signals;

    log_init(LOG_MAIN_FILE, "zawiadowca", COLOR_YELLOW);
    block_signals(&signals);
    ipc_attach(&ipc);
    log_msg("start, odjazd pociągu: kill -USR1 %d, zamknięcie dworca: kill -USR2 %d", (int)getpid(),
            (int)getpid());

    if (register_dispatcher(&ipc) == 0) {
        while (check_platform(&ipc)) {
            int sig = sigwaitinfo(&signals, NULL);

            if (sig == -1 && errno != EINTR) error_report(ERR_FATAL, "sigwaitinfo");
            if (sig == SIGUSR1) order_departure(&ipc);
            if (sig == SIGUSR2) close_station(&ipc);
        }
    }

    log_msg("koniec");
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
