/*
 * ipc.c - tworzenie, dołączanie i usuwanie struktur IPC (opis w ipc.h).
 */
#include "ipc.h"

#include "errors.h"

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <unistd.h>

/* Identyfikatory projektu dla ftok(), po jednym na strukturę */
#define PROJ_SHM    'S'
#define PROJ_SEM    'E'
#define PROJ_KASA   'K'
#define PROJ_TRAIN  'P'

/* Argument semctl(); w Linuksie program musi zdefiniować go sam */
union ipc_semun {
    int val;
    struct semid_ds *buf;
    unsigned short *array;
};

void program_path(const char *name, char *buf, size_t size)
{
    char exe[PATH_MAX];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    char *slash;

    if (len == -1) error_report(ERR_FATAL, "readlink /proc/self/exe");
    exe[len] = '\0';
    slash = strrchr(exe, '/');
    if (slash != NULL) *slash = '\0';
    snprintf(buf, size, "%s/%s", exe, name);
}

/* Tworzy klucz IPC dla danego identyfikatora projektu */
static key_t make_key(int proj)
{
    char path[PATH_MAX + 16];
    key_t key;

    program_path("metro", path, sizeof(path));
    key = ftok(path, proj);
    if (key == (key_t)-1) error_report(ERR_FATAL, "ftok");
    return key;
}

/* Oznacza wszystkie identyfikatory jako nieistniejące */
static void ipc_reset(ipc_t *ipc)
{
    ipc->shm_id = -1;
    ipc->sem_id = -1;
    ipc->kasa_q = -1;
    ipc->train_q = -1;
    ipc->station = NULL;
}

/*
 * Kończy proces, gdy struktura już istnieje (EEXIST) - to zwykle ślad po
 * przerwanej symulacji, a nie błąd programu, więc dajemy wskazówkę.
 */
static void fail_create(ipc_t *ipc, const char *where)
{
    int saved_errno = errno;

    ipc_remove(ipc);   /* usuwamy tylko to, co utworzyliśmy w tym wywołaniu */
    errno = saved_errno;
    if (errno == EEXIST)
        error_message(ERR_FATAL, "%s: struktury IPC symulacji już istnieją - działa inna symulacja "
                                 "albo zostały po przerwanej; w tym drugim przypadku usuń je "
                                 "poleceniem: make ipc-clean", where);
    error_report(ERR_FATAL, where);
}

void ipc_create(ipc_t *ipc)
{
    const int flags = IPC_CREAT | IPC_EXCL | PERM_OWNER;
    unsigned short init[SEM_COUNT];
    union ipc_semun arg;
    void *addr;
    /* Klucze liczymy przed utworzeniem czegokolwiek - błąd ftok() niczego nie zostawi */
    key_t shm_key = make_key(PROJ_SHM);
    key_t sem_key = make_key(PROJ_SEM);
    key_t kasa_key = make_key(PROJ_KASA);
    key_t train_key = make_key(PROJ_TRAIN);

    ipc_reset(ipc);

    ipc->shm_id = shmget(shm_key, sizeof(station_t), flags);
    if (ipc->shm_id == -1) fail_create(ipc, "shmget");

    ipc->sem_id = semget(sem_key, SEM_COUNT, flags);
    if (ipc->sem_id == -1) fail_create(ipc, "semget");

    ipc->kasa_q = msgget(kasa_key, flags);
    if (ipc->kasa_q == -1) fail_create(ipc, "msgget kasa");

    ipc->train_q = msgget(train_key, flags);
    if (ipc->train_q == -1) fail_create(ipc, "msgget pociąg");

    /* Mutex, wejścia i tor otwarte (1), miejsca i bilety 0, bo nie ma pociągu */
    memset(init, 0, sizeof(init));
    init[SEM_STATE] = 1;
    for (int i = 0; i < ENTRANCES; i++) init[SEM_ENTRANCE + i] = 1;
    init[SEM_TRACK] = 1;
    arg.array = init;
    if (semctl(ipc->sem_id, 0, SETALL, arg) == -1) fail_create(ipc, "semctl SETALL");

    addr = shmat(ipc->shm_id, NULL, 0);
    if (addr == (void *)-1) fail_create(ipc, "shmat");
    ipc->station = addr;
    memset(ipc->station, 0, sizeof(*ipc->station));
}

void ipc_attach(ipc_t *ipc)
{
    void *addr;

    ipc_reset(ipc);
    ipc->shm_id = (int)CHECK(shmget(make_key(PROJ_SHM), 0, 0), "shmget");
    ipc->sem_id = (int)CHECK(semget(make_key(PROJ_SEM), 0, 0), "semget");
    ipc->kasa_q = (int)CHECK(msgget(make_key(PROJ_KASA), 0), "msgget kasa");
    ipc->train_q = (int)CHECK(msgget(make_key(PROJ_TRAIN), 0), "msgget pociąg");

    addr = shmat(ipc->shm_id, NULL, 0);
    if (addr == (void *)-1) error_report(ERR_FATAL, "shmat");
    ipc->station = addr;
}

void ipc_detach(ipc_t *ipc)
{
    if (ipc->station == NULL) return;
    if (shmdt(ipc->station) == -1) error_report(ERR_WARN, "shmdt");
    ipc->station = NULL;
}

void ipc_remove(ipc_t *ipc)
{
    ipc_detach(ipc);

    if (ipc->train_q != -1 && msgctl(ipc->train_q, IPC_RMID, NULL) == -1)
        error_report(ERR_WARN, "msgctl IPC_RMID pociąg");
    if (ipc->kasa_q != -1 && msgctl(ipc->kasa_q, IPC_RMID, NULL) == -1)
        error_report(ERR_WARN, "msgctl IPC_RMID kasa");
    if (ipc->sem_id != -1 && semctl(ipc->sem_id, 0, IPC_RMID) == -1)
        error_report(ERR_WARN, "semctl IPC_RMID");
    if (ipc->shm_id != -1 && shmctl(ipc->shm_id, IPC_RMID, NULL) == -1)
        error_report(ERR_WARN, "shmctl IPC_RMID");

    ipc_reset(ipc);
}

int ipc_sem_op(const ipc_t *ipc, int num, int delta)
{
    struct sembuf op = {
        .sem_num = (unsigned short)num,
        .sem_op = (short)delta,
        .sem_flg = num < SEM_SEATS ? SEM_UNDO : 0,
    };

    if (semop(ipc->sem_id, &op, 1) == 0) return 0;
    /* EIDRM: usunięto w trakcie czekania, EINVAL: zestaw już nie istnieje */
    if (errno == EINTR || errno == EIDRM || errno == EINVAL) return -1;
    error_report(ERR_FATAL, "semop");
    return -1;
}

int ipc_sem_take(const ipc_t *ipc, int num)
{
    while (ipc_sem_wait(ipc, num) == -1)
        if (errno != EINTR) return -1;
    return 0;
}

int ipc_is_closed(const ipc_t *ipc)
{
    bool closed;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    closed = ipc->station->closed;
    ipc_sem_post(ipc, SEM_STATE);
    return closed ? 1 : 0;
}

void ipc_wake_dispatcher(const ipc_t *ipc)
{
    pid_t pid = ipc->station->dispatcher_pid;

    /* PID 0: zawiadowca jeszcze się nie zgłosił, stan peronu sprawdzi sam przy starcie */
    if (pid > 0 && kill(pid, SIG_PLATFORM) == -1 && errno != ESRCH) error_report(ERR_WARN, "kill zawiadowca");
}

int ipc_sem_take_until(const ipc_t *ipc, int num, const struct timespec *deadline)
{
    struct sembuf op = { .sem_num = (unsigned short)num, .sem_op = -1 };
    struct timespec now, left;

    CHECK(clock_gettime(CLOCK_MONOTONIC, &now), "clock_gettime");
    left.tv_sec = deadline->tv_sec - now.tv_sec;
    left.tv_nsec = deadline->tv_nsec - now.tv_nsec;
    if (left.tv_nsec < 0) {
        left.tv_sec--;
        left.tv_nsec += 1000000000L;
    }
    if (left.tv_sec < 0) {
        errno = EAGAIN;
        return -1;
    }
    if (semtimedop(ipc->sem_id, &op, 1, &left) == 0) return 0;
    if (errno == EAGAIN || errno == EINTR || errno == EIDRM || errno == EINVAL) return -1;
    error_report(ERR_FATAL, "semtimedop");
    return -1;
}

/* Wykonuje kilka operacji naraz mimo przerwań sygnałami; -1 gdy IPC usunięto */
static int sem_op_all(const ipc_t *ipc, struct sembuf *ops, size_t count, const char *where)
{
    while (semop(ipc->sem_id, ops, count) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, where);
    }
    return 0;
}

int ipc_take_seat(const ipc_t *ipc, direction_t direction, int people, bool bike, bool vip)
{
    const unsigned short seats = (unsigned short)(SEM_SEATS + direction);
    const unsigned short bikes = (unsigned short)(SEM_BIKES + direction);
    const unsigned short vip_wait = (unsigned short)(SEM_VIP_WAIT + direction);
    /* Zwykły pasażer rusza dopiero, gdy żaden VIP nie czeka (operacja 0) */
    struct sembuf normal[] = {
        { .sem_num = vip_wait, .sem_op = 0 },
        { .sem_num = seats, .sem_op = (short)-people },
        { .sem_num = bikes, .sem_op = -1 },
    };
    /* VIP z miejscem od razu dostaje też pierwszeństwo przy wejściu */
    struct sembuf priority[] = {
        { .sem_num = seats, .sem_op = (short)-people },
        { .sem_num = vip_wait, .sem_op = -1, .sem_flg = SEM_UNDO },
        { .sem_num = SEM_VIP_ENTRY, .sem_op = 1, .sem_flg = SEM_UNDO },
        { .sem_num = bikes, .sem_op = -1 },
    };

    if (!vip) return sem_op_all(ipc, normal, bike ? 3 : 2, "semop miejsce");
    if (ipc_sem_post(ipc, vip_wait) == -1) return -1;
    return sem_op_all(ipc, priority, bike ? 4 : 3, "semop miejsce VIP");
}

int ipc_take_entrance(const ipc_t *ipc, int entrance, bool vip)
{
    struct sembuf ops[] = {
        { .sem_num = (unsigned short)(SEM_ENTRANCE + entrance), .sem_op = -1, .sem_flg = SEM_UNDO },
        { .sem_num = SEM_VIP_ENTRY, .sem_op = 0 },
    };

    return sem_op_all(ipc, ops, vip ? 1 : 2, "semop wejście");
}

void ipc_sem_set(const ipc_t *ipc, int num, int value)
{
    union ipc_semun arg = { .val = value };

    CHECK(semctl(ipc->sem_id, num, SETVAL, arg), "semctl SETVAL");
}
