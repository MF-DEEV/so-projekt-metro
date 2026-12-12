/*
 * metro.c - proces startowy symulacji.
 *
 * Sprawdza parametry, uruchamia procesy ról przez fork() + exec(), czeka na ich
 * zakończenie i raportuje wynik. Tworzy struktury IPC przed uruchomieniem ról
 * i usuwa je po ich zakończeniu (także po błędzie krytycznym).
 */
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
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/* Katalog z programami ról (ten sam, w którym leży metro) */
static char bin_dir[PATH_MAX];

/* Struktury IPC symulacji (globalne, bo sprząta je funkcja wywoływana przy błędzie) */
static ipc_t ipc = { .shm_id = -1, .sem_id = -1, .kasa_q = -1, .train_q = -1, .station = NULL };

/* Maksymalna liczba ról uruchamianych przez metro (zawiadowca, kasy, maszyniści, generator) */
#define MAX_CHILDREN (FIXED_PROCESSES + PARAM_MAX_CASHIERS + PARAM_MAX_TRAINS)

/*
 * PID-y działających procesów ról (0 = wolne miejsce). Czyta je funkcja obsługi
 * sygnału, dlatego tablica jest volatile, a wpisy zmieniane pojedynczym przypisaniem.
 */
static volatile pid_t child_pids[MAX_CHILDREN];

/* Numer sygnału, który zażądał zakończenia symulacji (0 = brak żądania) */
static volatile sig_atomic_t stop_signal = 0;

/*
 * Obsługa SIGINT i SIGTERM: zapamiętuje sygnał i przekazuje SIGTERM wszystkim
 * rolom. kill() jest bezpieczne w funkcji obsługi sygnału, a przekazanie od razu
 * tutaj (a nie w pętli głównej) nie zostawia okna, w którym metro zablokowane
 * w wait() przegapiłoby żądanie. PID 0 pomijamy - kill(0) trafiłby całą grupę.
 */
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

/* Instaluje obsługę SIGINT i SIGTERM (bez SA_RESTART, żeby wait() zwracał EINTR) */
static void install_stop_handlers(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    CHECK(sigemptyset(&sa.sa_mask), "sigemptyset");
    /* w trakcie obsługi jednego sygnału drugi czeka, więc tablica nie jest czytana dwa razy naraz */
    CHECK(sigaddset(&sa.sa_mask, SIGINT), "sigaddset");
    CHECK(sigaddset(&sa.sa_mask, SIGTERM), "sigaddset");
    CHECK(sigaction(SIGINT, &sa, NULL), "sigaction SIGINT");
    CHECK(sigaction(SIGTERM, &sa, NULL), "sigaction SIGTERM");
}

/* Zapisuje PID nowej roli w pierwszym wolnym miejscu tablicy */
static void remember_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (child_pids[i] == 0) {
            child_pids[i] = pid;
            return;
        }
    }
}

/* Usuwa PID zakończonej roli, żeby sygnał nie trafił do obcego procesu o tym samym PID */
static void forget_child(pid_t pid)
{
    for (int i = 0; i < MAX_CHILDREN; i++) {
        if (child_pids[i] == pid) {
            child_pids[i] = 0;
            return;
        }
    }
}

/* Sprzątanie po błędzie krytycznym: usuwa struktury IPC */
static void cleanup_ipc(void)
{
    ipc_remove(&ipc);
}

/* Ustala katalog programów na podstawie ścieżki uruchomienia */
static void resolve_bin_dir(const char *argv0)
{
    ssize_t len = readlink("/proc/self/exe", bin_dir, sizeof(bin_dir) - 1);
    char *slash;

    if (len == -1) {
        /* brak /proc - korzystamy ze ścieżki z linii poleceń */
        snprintf(bin_dir, sizeof(bin_dir), "%s", argv0);
    } else {
        bin_dir[len] = '\0';
    }
    slash = strrchr(bin_dir, '/');
    if (slash != NULL) *slash = '\0';
    else snprintf(bin_dir, sizeof(bin_dir), ".");
}

/*
 * Uruchamia program roli jako proces potomny. args to tablica argumentów
 * zakończona NULL (bez nazwy programu). Zwraca PID dziecka albo -1, gdy
 * fork() się nie powiódł (błąd jest już zgłoszony).
 */
static pid_t spawn(const char *program, char *const args[])
{
    char path[PATH_MAX + 64];
    char *argv[16];
    int argc = 0;
    pid_t pid;

    snprintf(path, sizeof(path), "%s/%s", bin_dir, program);
    argv[argc++] = (char *)program;
    for (int i = 0; args != NULL && args[i] != NULL && argc < 15; i++) argv[argc++] = args[i];
    argv[argc] = NULL;

    pid = fork();
    if (pid == -1) {
        error_report(ERR_WARN, "fork");
        return -1;
    }
    if (pid == 0) {
        error_set_cleanup(NULL);   /* dziecko nie sprząta zasobów rodzica */
        /* exec przywraca rolom domyślną obsługę SIGINT/SIGTERM ustawionych w metro */
        execv(path, argv);
        error_report(ERR_WARN, path);   /* exec wraca tylko przy błędzie */
        _exit(EXIT_FAILURE);
    }
    remember_child(pid);
    /* sygnał mógł przyjść między fork() a zapisem PID - wtedy kończymy nową rolę od razu */
    if (stop_signal != 0) kill(pid, SIGTERM);
    return pid;
}

int main(int argc, char *argv[])
{
    params_t params;
    char id[16];
    int children = 0;
    int failed = 0;

    error_set_role("metro");
    switch (params_parse(argc, argv, &params)) {
    case 0: break;
    case PARAMS_HELP: return EXIT_SUCCESS;
    default: return EXIT_FAILURE;
    }

    resolve_bin_dir(argv[0]);
    log_init(LOG_MAIN_FILE, "metro", COLOR_NONE);
    log_msg("start: P=%d R=%d N=%d T=%ds A=%d-%ds B=%d-%ds K=%d M=%d ziarno=%u "
            "(miejsca dla pasażerów w limicie procesów: %d)",
            params.capacity, params.bikes, params.trains, params.stop_time, params.trip_a.min,
            params.trip_a.max, params.trip_b.min, params.trip_b.max, params.cashiers,
            params.passengers, params.seed, params.passenger_slots);

    ipc_create(&ipc);
    error_set_cleanup(cleanup_ipc);
    install_stop_handlers();
    log_msg("struktury IPC utworzone: shm=%d sem=%d kolejki=%d,%d", ipc.shm_id, ipc.sem_id,
            ipc.kasa_q, ipc.train_q);

    /*
     * Przy błędzie fork() albo po Ctrl+C nie uruchamiamy kolejnych ról,
     * ale czekamy na już działające.
     */
    if (spawn("zawiadowca", NULL) > 0) children++;
    else failed++;
    for (int i = 0; i < params.cashiers && failed == 0 && stop_signal == 0; i++) {
        snprintf(id, sizeof(id), "%d", i + 1);
        if (spawn("kasa", (char *const[]){id, NULL}) > 0) children++;
        else failed++;
    }
    for (int i = 0; i < params.trains && failed == 0 && stop_signal == 0; i++) {
        snprintf(id, sizeof(id), "%d", i + 1);
        if (spawn("maszynista", (char *const[]){id, NULL}) > 0) children++;
        else failed++;
    }
    if (failed == 0 && stop_signal == 0) {
        if (spawn("generator", NULL) > 0) children++;
        else failed++;
    }

    /* Czekamy na wszystkie procesy potomne (blokująco, bez aktywnego czekania) */
    while (children > 0) {
        int status;
        pid_t pid = wait(&status);

        if (pid == -1) {
            if (errno == EINTR) continue;   /* przerwane przez sygnał - czekamy dalej */
            error_report(ERR_WARN, "wait");
            break;
        }
        children--;
        forget_child(pid);
        if (WIFSIGNALED(status) && stop_signal != 0 &&
            (WTERMSIG(status) == SIGTERM || WTERMSIG(status) == SIGINT)) {
            /* rola zakończona na żądanie użytkownika - to nie jest błąd */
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
