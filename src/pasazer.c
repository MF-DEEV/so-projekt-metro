/* pasazer.c - pasażer metra: kupuje bilet i wsiada do pociągu, czasem z dzieckiem pod opieką */
#include "common.h"
#include "dziecko.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"
#include "params.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/msg.h>
#include <unistd.h>

typedef struct {
    direction_t direction;
    bool bike;
    bool vip;
    int age;
    int child_age;                  /* 0 = bez dziecka */
    child_t child;
} passenger_t;

/* Zamienia argument na true/false: yes albo no, inny tekst to błąd */
static bool parse_choice(const char *text, const char *yes, const char *no)
{
    if (strcmp(text, yes) == 0) return true;
    if (strcmp(text, no) != 0) error_message(ERR_FATAL, "niepoprawny argument: %s", text);
    return false;
}

/* Odczytuje argumenty: A|B, rower|bagaz, vip|zwykly, wiek, wiek dziecka (0 = brak) */
static void parse_passenger(int argc, char *argv[], passenger_t *p)
{
    if (argc != 6) error_message(ERR_FATAL, "oczekiwano argumentów: kierunek bagaż rodzaj wiek wiek_dziecka");
    p->direction = parse_choice(argv[1], "A", "B") ? DIR_A : DIR_B;
    p->bike = parse_choice(argv[2], "rower", "bagaz");
    p->vip = parse_choice(argv[3], "vip", "zwykly");
    if (parse_int(argv[4], "wiek", CHILD_AGE_LIMIT, INT_MAX, &p->age) == -1 ||
        parse_int(argv[5], "wiek dziecka", 0, CHILD_AGE_LIMIT - 1, &p->child_age) == -1)
        exit(EXIT_FAILURE);
}

/* TID dziecka albo 0, gdy pasażer jest sam */
static pid_t child_tid(const passenger_t *p)
{
    return p->child_age > 0 ? p->child.tid : 0;
}

/* Wysyła zgłoszenie (VIP tylko się rejestruje) i czeka na bilet; -1 gdy kolejka została usunięta */
static int buy_ticket(const ipc_t *ipc, const passenger_t *p, kasa_reply_t *ticket)
{
    kasa_request_t req = {
        .mtype = p->vip ? KASA_MSG_VIP : KASA_MSG_REQUEST,
        .pid = getpid(),
        .child_tid = child_tid(p),
        .direction = p->direction,
        .vip = p->vip,
    };

    while (msgsnd(ipc->kasa_q, &req, MSG_SIZE(kasa_request_t), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgsnd zgłoszenie do kasy");
    }
    while (msgrcv(ipc->kasa_q, ticket, MSG_SIZE(kasa_reply_t), getpid(), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgrcv bilet");
    }
    return 0;
}

/* Staje w kolejce do wejścia i wchodzi do niego; zwraca nr wejścia, -1 gdy IPC zniknęło */
static int enter(const ipc_t *ipc, const passenger_t *p)
{
    int *queue = ipc->station->queue_len;
    int entrance = ENTRANCE_BIKE;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (!p->bike) entrance = queue[0] <= queue[1] ? 0 : 1;
    queue[entrance]++;
    ipc_sem_post(ipc, SEM_STATE);

    if (ipc_take_entrance(ipc, entrance, p->vip) == -1) return -1;
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    queue[entrance]--;
    ipc_sem_post(ipc, SEM_STATE);
    return entrance;
}

/* Okazuje bilet maszyniście; 1 = bilet w kolejce, 0 = pociąg już nie wpuszcza, -1 gdy IPC zniknęło */
static int show_ticket(const ipc_t *ipc, const train_request_t *req)
{
    const station_t *st = ipc->station;
    int sent = 0;

    /* Wysłanie pod mutexem: po zamknięciu wsiadania nie dojdzie już żaden bilet */
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (!st->closed && st->train_present && st->direction == req->direction) {
        while ((sent = msgsnd(ipc->train_q, req, MSG_SIZE(train_request_t), 0)) == -1 && errno == EINTR) { }
        if (sent == -1 && errno != EIDRM && errno != EINVAL) error_report(ERR_FATAL, "msgsnd bilet");
        if (sent == 0) {
            ipc_sem_post(ipc, SEM_TICKETS);
            sent = 1;
        }
    }
    ipc_sem_post(ipc, SEM_STATE);
    return sent;
}

/* Jedna próba wejścia do pociągu; 1 = koniec czekania, 0 = próbuje dalej, -1 gdy IPC zniknęło */
static int try_board(const ipc_t *ipc, const kasa_reply_t *ticket, passenger_t *p)
{
    train_request_t req = {
        .mtype = p->vip ? TRAIN_MSG_VIP : TRAIN_MSG_NORMAL,
        .pid = getpid(),
        .ticket = ticket->ticket,
        .direction = ticket->direction,
        .bike = p->bike,
        .child_tid = child_tid(p),
    };
    train_reply_t reply = { .result = BOARD_FULL };
    int sent, closed;

    if (ipc_take_seat(ipc, ticket->direction, ticket->people, p->bike, p->vip) == -1) return -1;
    closed = ipc_is_closed(ipc);
    if (closed == 1) log_msg("dworzec zamknięty, opuszcza stację");
    if (closed != 0) {
        if (p->vip) ipc_sem_wait(ipc, SEM_VIP_ENTRY);
        return closed;
    }
    req.entrance = enter(ipc, p);
    if (req.entrance == -1) return -1;

    sent = show_ticket(ipc, &req);
    /* Bilet VIP-a jest już w kolejce, reszta może podchodzić do wejść */
    if (p->vip) ipc_sem_wait(ipc, SEM_VIP_ENTRY);
    while (sent == 1 && msgrcv(ipc->train_q, &reply, MSG_SIZE(train_reply_t), getpid(), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgrcv decyzja maszynisty");
    }
    /* Wejście zwalniamy dopiero, gdy dziecko też jest w pociągu */
    if (sent == 1 && reply.result == BOARD_OK && p->child_age > 0) {
        child_finish(&p->child, CHILD_BOARDS, reply.train_id);
        p->child_age = 0;
    }
    ipc_sem_post(ipc, SEM_ENTRANCE + req.entrance);
    if (sent == -1) return -1;

    if (reply.result == BOARD_CLOSED) {
        log_msg("dworzec zamknięty, opuszcza stację");
        return 1;
    }
    if (reply.result == BOARD_FULL) {
        log_msg("nie zdążył wsiąść, czeka na kolejny pociąg w kierunku %c", 'A' + ticket->direction);
        return 0;
    }
    if (reply.result == BOARD_OK)
        log_msg("jedzie pociągiem %d w kierunku %c", reply.train_id, 'A' + ticket->direction);
    else
        log_msg("bilet odrzucony, opuszcza stację");
    return 1;
}

int main(int argc, char *argv[])
{
    ipc_t ipc;
    passenger_t p;
    kasa_reply_t ticket;

    log_init(LOG_MAIN_FILE, "pasazer", COLOR_CYAN);
    parse_passenger(argc, argv, &p);
    ipc_attach(&ipc);
    if (p.child_age > 0) child_start(&p.child, p.child_age);
    log_msg("przychodzi na stację, kierunek %c, wiek %d%s%s%s", 'A' + p.direction, p.age,
            p.bike ? ", z rowerem" : "", p.vip ? ", VIP" : "", p.child_age > 0 ? ", z dzieckiem" : "");

    if (buy_ticket(&ipc, &p, &ticket) == -1) {
        log_msg("kasa nieczynna, opuszcza stację");
    } else if (ticket.ticket == 0) {
        log_msg("nie dostał biletu, opuszcza stację");
    } else {
        log_msg("ma bilet nr %d na kierunek %c (stanowisko %d)", ticket.ticket,
                'A' + ticket.direction, ticket.cashier);
        while (try_board(&ipc, &ticket, &p) == 0) { }
    }
    if (p.child_age > 0) child_finish(&p.child, CHILD_LEAVES, 0);

    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
