/* pasazer.c - pasażer metra: kupuje bilet na kierunek A lub B i wsiada do pociągu */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/msg.h>
#include <unistd.h>

/* Odczytuje kierunek z argumentu ("A" albo "B") */
static direction_t parse_direction(int argc, char *argv[])
{
    if (argc < 2) error_message(ERR_FATAL, "brak kierunku");
    if (strcmp(argv[1], "A") == 0) return DIR_A;
    if (strcmp(argv[1], "B") != 0) error_message(ERR_FATAL, "niepoprawny kierunek: %s", argv[1]);
    return DIR_B;
}

/* Wysyła zgłoszenie i czeka na bilet; -1 gdy kolejka została usunięta */
static int buy_ticket(const ipc_t *ipc, direction_t direction, kasa_reply_t *ticket)
{
    kasa_request_t req = { .mtype = KASA_MSG_REQUEST, .pid = getpid(), .direction = direction };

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

/* Odczytuje bagaż z argumentu ("bagaz" albo "rower") */
static bool parse_bike(int argc, char *argv[])
{
    if (argc < 3) error_message(ERR_FATAL, "brak rodzaju bagażu");
    if (strcmp(argv[2], "rower") == 0) return true;
    if (strcmp(argv[2], "bagaz") != 0) error_message(ERR_FATAL, "niepoprawny bagaż: %s", argv[2]);
    return false;
}

/* Staje w kolejce do wejścia i wchodzi do niego; zwraca nr wejścia, -1 gdy IPC zniknęło */
static int enter(const ipc_t *ipc, bool bike)
{
    int *queue = ipc->station->queue_len;
    int entrance = ENTRANCE_BIKE;

    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (!bike) entrance = queue[0] <= queue[1] ? 0 : 1;
    queue[entrance]++;
    ipc_sem_post(ipc, SEM_STATE);

    if (ipc_sem_take(ipc, SEM_ENTRANCE + entrance) == -1) return -1;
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
static int try_board(const ipc_t *ipc, const kasa_reply_t *ticket, bool bike)
{
    train_request_t req = {
        .mtype = TRAIN_MSG_NORMAL,
        .pid = getpid(),
        .ticket = ticket->ticket,
        .direction = ticket->direction,
        .bike = bike,
    };
    train_reply_t reply = { .result = BOARD_FULL };
    int sent, closed;

    if (ipc_take_seat(ipc, ticket->direction, bike) == -1) return -1;
    closed = ipc_is_closed(ipc);
    if (closed == 1) log_msg("dworzec zamknięty, opuszcza stację");
    if (closed != 0) return closed;
    req.entrance = enter(ipc, bike);
    if (req.entrance == -1) return -1;

    sent = show_ticket(ipc, &req);
    while (sent == 1 && msgrcv(ipc->train_q, &reply, MSG_SIZE(train_reply_t), getpid(), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgrcv decyzja maszynisty");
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
    direction_t direction;
    bool bike;
    kasa_reply_t ticket;

    log_init(LOG_MAIN_FILE, "pasazer", COLOR_CYAN);
    direction = parse_direction(argc, argv);
    bike = parse_bike(argc, argv);
    ipc_attach(&ipc);
    log_msg("przychodzi na stację, kierunek %c%s", 'A' + direction, bike ? ", z rowerem" : "");

    if (buy_ticket(&ipc, direction, &ticket) == -1) {
        log_msg("kasa nieczynna, opuszcza stację");
    } else if (ticket.ticket == 0) {
        log_msg("nie dostał biletu, opuszcza stację");
    } else {
        log_msg("ma bilet nr %d na kierunek %c (stanowisko %d)", ticket.ticket,
                'A' + ticket.direction, ticket.cashier);
        while (try_board(&ipc, &ticket, bike) == 0) { }
    }

    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
