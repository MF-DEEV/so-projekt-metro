/* metro.c - start symulacji: walidacja, IPC, fork+exec ról, wait, sprzątanie */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"
#include "params.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/msg.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Struktury IPC (globalne dla cleanup_ipc) */
static ipc_t ipc = { .shm_id = -1, .sem_id = -1, .kasa_q = -1, .train_q = -1, .station = NULL };

/* Maksymalna liczba ról */
#define MAX_CHILDREN (FIXED_PROCESSES + PARAM_MAX_CASHIERS + PARAM_MAX_TRAINS)

/* PID-y działających ról (0 = wolne), czytane w obsłudze sygnału */
static volatile pid_t child_pids[MAX_CHILDREN];

/* Sygnał kończący symulację (0 = brak) */
static volatile sig_atomic_t stop_signal = 0;

/* SIGINT/SIGTERM: przekazuje SIGTERM rolom (kill od razu, bez okna przed wait) */
static void on_stop_signal(int sig)
{
    int saved_errno = errno;

    stop_signal = sig;
    for (int i = 0; i < MAX_CHILDREN; i++) {
        pid_t pid = child_pids[i];
        if (pid > 0) kill(pid, SIGTERM);
    }
    errno = saved_errno;
}

/* Instaluje obsługę SIGINT/SIGTERM bez SA_RESTART */
static void install_stop_handlers(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    CHECK(sigemptyset(&sa.sa_mask), "sigemptyset");
    CHECK(sigaddset(&sa.sa_mask, SIGINT), "sigaddset");
    CHECK(sigaddset(&sa.sa_mask, SIGTERM), "sigaddset");
    CHECK(sigaction(SIGINT, &sa, NULL), "sigaction SIGINT");
    CHECK(sigaction(SIGTERM, &sa, NULL), "sigaction SIGTERM");
}

/* Zapisuje PID nowej roli */
static void remember_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (child_pids[i] == 0) {
            child_pids[i] = pid;
            return;
        }
    }
}

/* Usuwa PID zakończonej roli */
static void forget_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (child_pids[i] == pid) {
            child_pids[i] = 0;
            return;
        }
    }
}

/* Sprzątanie IPC po błędzie krytycznym */
static void cleanup_ipc(void)
{
    ipc_remove(&ipc);
}

/* Wysyła kasom polecenie końca (odbiorą je po obsłużeniu zgłoszeń) */
static void stop_cashiers(int cashiers)
{
    kasa_request_t msg = { .mtype = KASA_MSG_STOP };

    int sent = 0;

    /* Po Ctrl+C kasy i tak dostają SIGTERM */
    while (sent < cashiers && stop_signal == 0) {
        if (msgsnd(ipc.kasa_q, &msg, MSG_SIZE(kasa_request_t), 0) == 0) {
            sent++;
        } else if (errno != EINTR) {
            error_report(ERR_WARN, "msgsnd koniec kasy");
            return;
        }
    }
}

/* Ogłasza pociągom, że nie ma już pasażerów */
static void finish_trains(void)
{
    if (ipc_sem_take(&ipc, SEM_STATE) == -1) return;
    ipc.station->finished = true;
    if (ipc.station->train_present) ipc_sem_post(&ipc, SEM_TICKETS);   /* budzi maszynistę na peronie */
    ipc_sem_post(&ipc, SEM_STATE);
}

/* Ogłasza zawiadowcy, że wszystkie pociągi skończyły pracę */
static void finish_dispatcher(void)
{
    if (ipc_sem_take(&ipc, SEM_STATE) == -1) return;
    ipc.station->trains_done = true;
    ipc_wake_dispatcher(&ipc);
    ipc_sem_post(&ipc, SEM_STATE);
}

/* Sprawdza, czy zakończony proces to maszynista */
static bool is_train(const pid_t *trains, int count, pid_t pid)
{
    for (int i = 0; i < count; i++)
        if (trains[i] == pid) return true;
    return false;
}

/* Potomek: domyślna obsługa sygnałów przed exec, inaczej handler rodzica by je połknął */
static void reset_stop_signals(const sigset_t *mask)
{
    if (signal(SIGINT, SIG_DFL) == SIG_ERR) error_report(ERR_WARN, "signal SIGINT");
    if (signal(SIGTERM, SIG_DFL) == SIG_ERR) error_report(ERR_WARN, "signal SIGTERM");
    if (sigprocmask(SIG_SETMASK, mask, NULL) == -1) error_report(ERR_WARN, "sigprocmask");
}

/* fork+exec roli; zwraca PID albo -1 */
static pid_t spawn(const char *program, char *const args[])
{
    char path[PATH_MAX + 64];
    char *argv[16];
    int argc = 0;
    sigset_t block, old;
    pid_t pid;

    program_path(program, path, sizeof(path));
    argv[argc++] = (char *)program;
    for (int i = 0; args != NULL && args[i] != NULL && argc < 15; i++) argv[argc++] = args[i];
    argv[argc] = NULL;

    /* Sygnał czeka, aż rodzic zapisze PID, a potomek przywróci domyślną obsługę */
    CHECK(sigemptyset(&block), "sigemptyset");
    CHECK(sigaddset(&block, SIGINT), "sigaddset");
    CHECK(sigaddset(&block, SIGTERM), "sigaddset");
    CHECK(sigprocmask(SIG_BLOCK, &block, &old), "sigprocmask");

    pid = fork();
    if (pid == 0) {
        error_set_cleanup(NULL);   /* dziecko nie sprząta zasobów rodzica */
        reset_stop_signals(&old);
        execv(path, argv);
        error_report(ERR_WARN, path);   /* exec wraca tylko przy błędzie */
        _exit(EXIT_FAILURE);
    }
    if (pid == -1) error_report(ERR_WARN, "fork");
    if (pid > 0) {
        remember_child(pid);
        /* sygnał, który przyszedł jeszcze przed fork() */
        if (stop_signal != 0 && kill(pid, SIGTERM) == -1) error_report(ERR_WARN, "kill");
    }
    CHECK(sigprocmask(SIG_SETMASK, &old, NULL), "sigprocmask");
    return pid;
}

int main(int argc, char *argv[])
{
    params_t params;
    char id[16], capacity[16], bikes[16], stop_time[16], seed[16];
    char trip_a[2][16], trip_b[2][16];
    int children = 0;
    int failed = 0;
    int cashiers = 0;
    pid_t generator = -1;
    pid_t dispatcher;
    pid_t trains[PARAM_MAX_TRAINS];
    int started_trains = 0;
    int running_trains;

    error_set_role("metro");
    switch (params_parse(argc, argv, &params)) {
    case 0: break;
    case PARAMS_HELP: return EXIT_SUCCESS;
    default: return EXIT_FAILURE;
    }

    log_init(LOG_MAIN_FILE, "metro", COLOR_NONE);
    log_msg("start: P=%d R=%d N=%d T=%ds A=%d-%ds B=%d-%ds K=%d M=%d ziarno=%u rowery=%d%% VIP=%d‰ dzieci=%d%% "
            "(miejsca dla pasażerów w limicie procesów: %d)",
            params.capacity, params.bikes, params.trains, params.stop_time, params.trip_a.min,
            params.trip_a.max, params.trip_b.min, params.trip_b.max, params.cashiers,
            params.passengers, params.seed, params.bike_percent, params.vip_permille, params.child_percent,
            params.passenger_slots);

    /* Handlery przed IPC: sygnał w trakcie tworzenia nie zostawi struktur w systemie */
    install_stop_handlers();
    ipc_create(&ipc);
    error_set_cleanup(cleanup_ipc);
    log_msg("struktury IPC utworzone: shm=%d sem=%d kolejki=%d,%d", ipc.shm_id, ipc.sem_id,
            ipc.kasa_q, ipc.train_q);

    /* Po błędzie fork() albo Ctrl+C nie uruchamiamy kolejnych ról */
    dispatcher = spawn("zawiadowca", NULL);
    if (dispatcher > 0) children++;
    else failed++;
    for (int i = 0; i < params.cashiers && failed == 0 && stop_signal == 0; i++) {
        snprintf(id, sizeof(id), "%d", i + 1);
        if (spawn("kasa", (char *const[]){id, NULL}) > 0) {
            children++;
            cashiers++;
        } else {
            failed++;
        }
    }
    snprintf(capacity, sizeof(capacity), "%d", params.capacity);
    snprintf(bikes, sizeof(bikes), "%d", params.bikes);
    snprintf(stop_time, sizeof(stop_time), "%d", params.stop_time);
    snprintf(seed, sizeof(seed), "%u", params.seed);
    snprintf(trip_a[0], sizeof(trip_a[0]), "%d", params.trip_a.min);
    snprintf(trip_a[1], sizeof(trip_a[1]), "%d", params.trip_a.max);
    snprintf(trip_b[0], sizeof(trip_b[0]), "%d", params.trip_b.min);
    snprintf(trip_b[1], sizeof(trip_b[1]), "%d", params.trip_b.max);
    for (int i = 0; i < params.trains && failed == 0 && stop_signal == 0; i++) {
        snprintf(id, sizeof(id), "%d", i + 1);
        pid_t pid = spawn("maszynista", (char *const[]){id, capacity, bikes, stop_time, trip_a[0], trip_a[1],
                                                        trip_b[0], trip_b[1], seed, NULL});
        if (pid > 0) {
            children++;
            trains[started_trains++] = pid;
        } else {
            failed++;
        }
    }
    if (failed == 0 && stop_signal == 0) {
        char total[16], slots[16], bike_percent[16], vip_permille[16], child_percent[16];

        snprintf(total, sizeof(total), "%d", params.passengers);
        snprintf(slots, sizeof(slots), "%d", params.passenger_slots);
        /* Przy R = 0 rower nigdy by nie wsiadł, więc nikt z nim nie przychodzi */
        snprintf(bike_percent, sizeof(bike_percent), "%d", params.bikes > 0 ? params.bike_percent : 0);
        snprintf(vip_permille, sizeof(vip_permille), "%d", params.vip_permille);
        /* Opiekun z dzieckiem potrzebuje dwóch miejsc w jednym pociągu */
        snprintf(child_percent, sizeof(child_percent), "%d", params.capacity > 1 ? params.child_percent : 0);
        generator = spawn("generator", (char *const[]){total, slots, seed, bike_percent, vip_permille,
                                                       child_percent, NULL});
        if (generator > 0) children++;
        else failed++;
    }
    /* Bez generatora nikt nie przyjdzie na stację */
    if (generator <= 0) {
        stop_cashiers(cashiers);
        finish_trains();
    }
    running_trains = started_trains;
    if (running_trains == 0) finish_dispatcher();

    /* Czekamy na role (blokująco) */
    while (children > 0) {
        int status;
        pid_t pid = wait(&status);

        if (pid == -1) {
            if (errno == EINTR) continue;   /* sygnał - czekamy dalej */
            error_report(ERR_WARN, "wait");
            break;
        }
        children--;
        forget_child(pid);
        if (pid == generator) {
            stop_cashiers(cashiers);
            finish_trains();
        }
        if (is_train(trains, started_trains, pid) && --running_trains == 0) finish_dispatcher();
        if (pid == dispatcher && running_trains > 0 && stop_signal == 0) {
            /* Bez ogłoszeń żaden pociąg nie wjedzie na peron */
            log_msg("zawiadowca zakończył się przed pociągami, przerwanie symulacji");
            on_stop_signal(SIGTERM);
        }
        if (WIFSIGNALED(status) && stop_signal != 0 &&
            (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGINT)) {
            /* zakończenie na żądanie to nie błąd */
            log_msg("proces %d zakończony na polecenie (sygnał %d)", (int)pid, WTERMSIG(status));
        } else if (WIFSIGNALED(status)) {
            failed++;
            log_msg("proces %d zakończony sygnałem %d", (int)pid, WTERMSIG(status));
        } else if (WIFEXITED(status) && WEXITSTATUS(status) != EXIT_SUCCESS) {
            failed++;
            log_msg("proces %d zakończył się z kodem %d", (int)pid, WEXITSTATUS(status));
        }
    }

    if (stop_signal != 0) log_msg("symulacja przerwana sygnałem %d", (int)stop_signal);

    /* Wszystkie role zakończone - nikt już nie korzysta z IPC */
    error_set_cleanup(NULL);
    ipc_remove(&ipc);
    log_msg("struktury IPC usunięte");

    log_msg("koniec symulacji, procesy zakończone z błędem: %d", failed);
    log_close();
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
