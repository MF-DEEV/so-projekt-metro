/* generator.c - tworzy pasażerów w losowych momentach, pilnując limitu procesów */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"
#include "params.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Największy odstęp między kolejnymi pasażerami [ms] */
#define MAX_GAP_MS 20

/* Ustawiane po SIGTERM: nie tworzymy kolejnych pasażerów */
static volatile sig_atomic_t stop = 0;

static int alive = 0;    /* pasażerowie, których jeszcze nie odebrał wait() */
static int failed = 0;   /* pasażerowie zakończeni błędem */

/* SIGTERM: przekazuje go całej grupie, czyli wszystkim pasażerom */
static void on_stop_signal(int sig)
{
    int saved_errno = errno;

    if (stop) return;   /* własny sygnał wysłany do grupy */
    stop = 1;
    kill(0, sig);
    errno = saved_errno;
}

/* Tworzy pasażera (SIGTERM wstrzymany na czas fork); 0 po SIGTERM, -1 przy błędzie */
static pid_t spawn_passenger(const char *path, const char *direction, const char *luggage,
                             const char *kind)
{
    sigset_t block, old;
    pid_t pid = 0;

    CHECK(sigemptyset(&block), "sigemptyset");
    CHECK(sigaddset(&block, SIGTERM), "sigaddset");
    CHECK(sigprocmask(SIG_BLOCK, &block, &old), "sigprocmask");

    if (!stop) {
        pid = fork();
        if (pid == 0) {
            if (signal(SIGTERM, SIG_DFL) == SIG_ERR) error_report(ERR_WARN, "signal SIGTERM");
            if (sigprocmask(SIG_SETMASK, &old, NULL) == -1) error_report(ERR_WARN, "sigprocmask");
            execl(path, "pasazer", direction, luggage, kind, (char *)NULL);
            error_report(ERR_WARN, path);
            _exit(EXIT_FAILURE);
        }
    }
    if (pid == -1) error_report(ERR_WARN, "fork pasażera");
    if (pid > 0) alive++;

    CHECK(sigprocmask(SIG_SETMASK, &old, NULL), "sigprocmask");
    return pid;
}

/* Odbiera jednego zakończonego pasażera; false, gdy nie ma kogo odebrać */
static bool reap(int options)
{
    int status;
    pid_t pid = waitpid(-1, &status, options);

    if (pid == -1 && errno == EINTR) return true;
    if (pid == -1 && errno != ECHILD) error_report(ERR_FATAL, "waitpid");
    if (pid <= 0) return false;

    alive--;
    if (stop && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM) return true;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != EXIT_SUCCESS) failed++;
    return true;
}

/* Czeka losowy czas do przyjścia następnego pasażera (sygnał przerywa czekanie) */
static void wait_for_next(void)
{
    struct timespec gap = { .tv_nsec = (rand() % (MAX_GAP_MS + 1)) * 1000000L };

    if (nanosleep(&gap, NULL) == -1 && errno != EINTR) error_report(ERR_WARN, "nanosleep");
}

int main(int argc, char *argv[])
{
    ipc_t ipc;
    struct sigaction sa;
    char path[PATH_MAX + 16];
    int total, slots, seed, bike_percent, vip_permille;
    int created = 0;
    pid_t pid;

    log_init(LOG_MAIN_FILE, "generator", COLOR_MAGENTA);
    if (argc != 6) error_message(ERR_FATAL, "oczekiwano argumentów: pasażerowie miejsca ziarno rowery%% vip‰");
    if (parse_int(argv[1], "pasażerowie", 1, INT_MAX, &total) == -1 ||
        parse_int(argv[2], "miejsca", 1, INT_MAX, &slots) == -1 ||
        parse_int(argv[3], "ziarno", 0, INT_MAX, &seed) == -1 ||
        parse_int(argv[4], "udział rowerów", 0, 100, &bike_percent) == -1 ||
        parse_int(argv[5], "udział VIP-ów", 0, 1000, &vip_permille) == -1)
        return EXIT_FAILURE;
    program_path("pasazer", path, sizeof(path));
    srand((unsigned int)seed);

    /* Własna grupa procesów, żeby kill(0) trafiał tylko w pasażerów */
    CHECK(setpgid(0, 0), "setpgid");
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    CHECK(sigemptyset(&sa.sa_mask), "sigemptyset");
    CHECK(sigaction(SIGTERM, &sa, NULL), "sigaction SIGTERM");
    ipc_attach(&ipc);
    log_msg("start (pasażerowie: %d, jednocześnie najwyżej %d)", total, slots);

    while (created < total && !stop) {
        const char *direction, *luggage;
        bool vip;

        while (reap(WNOHANG)) { }
        if (alive >= slots) {
            reap(0);
            continue;
        }
        if (ipc_is_closed(&ipc) != 0) {
            log_msg("dworzec zamknięty, nikt więcej nie przychodzi");
            break;
        }
        direction = rand() % 2 == 0 ? "A" : "B";
        vip = rand() % 1000 < vip_permille;
        luggage = !vip && rand() % 100 < bike_percent ? "rower" : "bagaz";
        pid = spawn_passenger(path, direction, luggage, vip ? "vip" : "zwykly");
        if (pid == -1) {
            failed++;
            break;
        }
        if (pid > 0) created++;
        wait_for_next();
    }
    while (alive > 0 && reap(0)) { }

    log_msg("koniec (utworzeni pasażerowie: %d, zakończeni błędem: %d)", created, failed);
    ipc_detach(&ipc);
    log_close();
    return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
