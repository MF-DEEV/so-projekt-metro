/* maszynista.c - prowadzi jeden pociąg: wpuszcza pasażerów z biletem, pilnuje P i R, odjeżdża co T */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"
#include "params.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/msg.h>
#include <time.h>

typedef struct {
    int id;
    int capacity;
    int bikes;
    int stop_time;
    range_t trip[2];
    direction_t direction;
} train_t;

/* Odczytuje argumenty: numer pociągu, P, R, T, zakresy Ti dla A i B, ziarno */
static void parse_train(int argc, char *argv[], train_t *train)
{
    int seed;

    if (argc != 10) error_message(ERR_FATAL, "oczekiwano argumentów: numer P R T Amin Amax Bmin Bmax ziarno");
    if (parse_int(argv[1], "numer", 1, PARAM_MAX_TRAINS, &train->id) == -1 ||
        parse_int(argv[2], "P", 1, INT_MAX, &train->capacity) == -1 ||
        parse_int(argv[3], "R", 0, INT_MAX, &train->bikes) == -1 ||
        parse_int(argv[4], "T", 1, INT_MAX, &train->stop_time) == -1 ||
        parse_int(argv[5], "Ti A min", 1, INT_MAX, &train->trip[DIR_A].min) == -1 ||
        parse_int(argv[6], "Ti A max", train->trip[DIR_A].min, INT_MAX, &train->trip[DIR_A].max) == -1 ||
        parse_int(argv[7], "Ti B min", 1, INT_MAX, &train->trip[DIR_B].min) == -1 ||
        parse_int(argv[8], "Ti B max", train->trip[DIR_B].min, INT_MAX, &train->trip[DIR_B].max) == -1 ||
        parse_int(argv[9], "ziarno", 0, INT_MAX, &seed) == -1)
        exit(EXIT_FAILURE);
    srand((unsigned int)seed + (unsigned int)train->id);
    train->direction = train->id % 2 == 1 ? DIR_A : DIR_B;
}

/* Sprawdza bilet i limity, przy zgodzie dolicza pasażera; -1 gdy IPC zniknęło */
static int check_ticket(const ipc_t *ipc, const train_t *train, const train_request_t *req)
{
    station_t *st = ipc->station;
    train_reply_t reply = { .mtype = req->pid, .result = BOARD_OK, .train_id = train->id };
    const int people = req->child_tid > 0 ? 2 : 1;
    char child[48] = "";

    if (people == 2) snprintf(child, sizeof(child), " z dzieckiem TID %d", (int)req->child_tid);
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (st->closed) {
        reply.result = BOARD_CLOSED;
    } else if (req->ticket < 1 || req->ticket > st->last_ticket || req->direction != train->direction) {
        reply.result = BOARD_BAD_TICKET;
    } else if (st->passengers + people > train->capacity || (req->bike && st->bikes >= train->bikes)) {
        reply.result = BOARD_FULL;
    } else {
        st->passengers += people;
        if (req->bike) st->bikes++;
    }
    /* Wpis pod mutexem: w logu nikt nie wsiada po zamknięciu dworca */
    if (reply.result == BOARD_OK)
        log_msg("pociąg %d: wsiada pasażer %d%s%s%s wejściem %d, bilet nr %d (pasażerowie %d/%d, rowery %d/%d)",
                train->id, (int)req->pid, req->mtype == TRAIN_MSG_VIP ? " (VIP)" : "", child,
                req->bike ? " z rowerem" : "", req->entrance + 1,
                req->ticket, st->passengers, train->capacity, st->bikes, train->bikes);
    else
        log_msg("pociąg %d: odmowa dla pasażera %d (%s)", train->id, (int)req->pid,
                reply.result == BOARD_FULL ? "brak miejsc" :
                reply.result == BOARD_CLOSED ? "dworzec zamknięty" : "nieważny bilet");
    ipc_sem_post(ipc, SEM_STATE);

    while (msgsnd(ipc->train_q, &reply, MSG_SIZE(train_reply_t), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgsnd odpowiedź maszynisty");
    }
    return 0;
}

/* Kontroluje jeden okazany bilet; 1 = obsłużony, 0 = nikt nie czeka, -1 gdy IPC zniknęło */
static int serve_one(const ipc_t *ipc, const train_t *train)
{
    train_request_t req;

    while (msgrcv(ipc->train_q, &req, MSG_SIZE(train_request_t), -TRAIN_MSG_NORMAL, IPC_NOWAIT) == -1) {
        if (errno == EINTR) continue;
        if (errno == ENOMSG) return 0;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgrcv kontrola biletu");
    }
    return check_ticket(ipc, train, &req) == -1 ? -1 : 1;
}

/* Czeka, aż zawiadowca ogłosi kierunek pociągu; -1 gdy IPC zniknęło */
static int wait_for_announcement(const ipc_t *ipc, const train_t *train)
{
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    ipc->station->arriving_id = train->id;
    ipc->station->arriving_dir = train->direction;
    ipc_wake_dispatcher(ipc);
    ipc_sem_post(ipc, SEM_STATE);
    return ipc_sem_take(ipc, SEM_ANNOUNCED);
}

/* Podstawia pociąg i udostępnia miejsca; -1 gdy dworzec zamknięto albo IPC zniknęło */
static int open_train(const ipc_t *ipc, const train_t *train)
{
    station_t *st = ipc->station;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (st->closed) {
        ipc_sem_post(ipc, SEM_STATE);
        return -1;
    }
    st->train_id = train->id;
    st->direction = train->direction;
    st->passengers = 0;
    st->bikes = 0;
    st->depart_now = false;
    st->train_present = true;
    log_msg("pociąg %d: wjazd na peron, kierunek %c", train->id, 'A' + train->direction);
    ipc_sem_set(ipc, SEM_BIKES + train->direction, train->bikes);
    ipc_sem_set(ipc, SEM_SEATS + train->direction, train->capacity);
    ipc_sem_post(ipc, SEM_STATE);
    return 0;
}

/* Sprawdza, czy pociąg ma odjechać przed upływem T; -1 gdy IPC zniknęło */
static int should_depart(const ipc_t *ipc)
{
    const station_t *st = ipc->station;
    int depart;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    /* Gdy nie ma już pasażerów, pusty pociąg nie czeka do końca postoju */
    depart = st->depart_now || st->closed || (st->finished && st->passengers == 0);
    ipc_sem_post(ipc, SEM_STATE);
    return depart;
}

/* Wpuszcza pasażerów przez czas T albo do polecenia odjazdu; -1 gdy IPC zniknęło */
static int board(const ipc_t *ipc, const train_t *train)
{
    struct timespec deadline;

    CHECK(clock_gettime(CLOCK_MONOTONIC, &deadline), "clock_gettime");
    deadline.tv_sec += train->stop_time;
    for (;;) {
        if (ipc_sem_take_until(ipc, SEM_TICKETS, &deadline) == 0) {
            int depart;

            if (serve_one(ipc, train) == -1) return -1;
            depart = should_depart(ipc);
            if (depart != 0) return depart == 1 ? 0 : -1;
        } else if (errno == EAGAIN) {
            return 0;
        } else if (errno != EINTR) {
            return -1;
        }
    }
}

/* Zamyka wsiadanie i odjeżdża; 1 = pusty pociąg kończy pracę bez kursu, -1 gdy IPC zniknęło */
static int depart(const ipc_t *ipc, const train_t *train, int *passengers)
{
    station_t *st = ipc->station;
    int served;
    bool last;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    st->train_present = false;
    last = st->finished || st->closed;
    /* Po zamknięciu dworca semafory miejsc mają dalej wypuszczać czekających */
    if (!st->closed) {
        ipc_sem_set(ipc, SEM_SEATS + train->direction, 0);
        ipc_sem_set(ipc, SEM_BIKES + train->direction, 0);
    }
    ipc_sem_post(ipc, SEM_STATE);

    /* Kto już okazał bilet, musi dostać odpowiedź, inaczej nie zwolni wejścia */
    while ((served = serve_one(ipc, train)) == 1) { }
    if (served == -1) return -1;
    ipc_sem_set(ipc, SEM_TICKETS, 0);

    for (int i = 0; i < ENTRANCES; i++)
        if (ipc_sem_take(ipc, SEM_ENTRANCE + i) == -1) return -1;
    *passengers = st->passengers;
    last = last && *passengers == 0;
    if (last)
        log_msg("pociąg %d: pusty, nie ma już kogo wieźć, zjeżdża z peronu", train->id);
    else
        log_msg("pociąg %d: odjazd w kierunku %c, pasażerowie %d/%d, rowery %d/%d, wejścia puste", train->id,
                'A' + train->direction, *passengers, train->capacity, st->bikes, train->bikes);
    for (int i = 0; i < ENTRANCES; i++) ipc_sem_post(ipc, SEM_ENTRANCE + i);
    return last ? 1 : 0;
}

/* Kurs do celu i z powrotem: losowy czas Ti z zakresu dla kierunku */
static void travel(const train_t *train, int passengers)
{
    const range_t *range = &train->trip[train->direction];
    struct timespec left = { .tv_sec = range->min + rand() % (range->max - range->min + 1) };
    int seconds = (int)left.tv_sec;

    while (nanosleep(&left, &left) == -1)
        if (errno != EINTR) error_report(ERR_FATAL, "nanosleep");
    log_msg("pociąg %d: powrót z kierunku %c po %d s, dowiezieni pasażerowie: %d", train->id,
            'A' + train->direction, seconds, passengers);
}

/* Sprawdza, czy ktoś może jeszcze wsiąść: są pasażerowie i dworzec jest otwarty */
static bool work_left(const ipc_t *ipc)
{
    bool finished;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return false;
    finished = ipc->station->finished || ipc->station->closed;
    ipc_sem_post(ipc, SEM_STATE);
    return !finished;
}

int main(int argc, char *argv[])
{
    ipc_t ipc;
    train_t train;
    int trips = 0;
    int passengers = 0;

    log_init(LOG_MAIN_FILE, "maszynista", COLOR_BLUE);
    parse_train(argc, argv, &train);
    ipc_attach(&ipc);
    log_msg("start (nr %d)", train.id);

    while (ipc_sem_take(&ipc, SEM_TRACK) == 0) {
        bool ok = work_left(&ipc) && wait_for_announcement(&ipc, &train) == 0 &&
                  open_train(&ipc, &train) == 0 && board(&ipc, &train) == 0 &&
                  depart(&ipc, &train, &passengers) == 0;

        ipc_sem_post(&ipc, SEM_TRACK);
        if (!ok) break;
        trips++;
        travel(&train, passengers);
        train.direction = train.direction == DIR_A ? DIR_B : DIR_A;
    }

    log_msg("koniec (nr %d, kursy: %d)", train.id, trips);
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
