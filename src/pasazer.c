/* pasazer.c - pasażer metra: przychodzi na stację i kupuje bilet na kierunek A lub B */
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

int main(int argc, char *argv[])
{
    ipc_t ipc;
    direction_t direction;
    kasa_reply_t ticket;

    log_init(LOG_MAIN_FILE, "pasazer", COLOR_CYAN);
    direction = parse_direction(argc, argv);
    ipc_attach(&ipc);
    log_msg("przychodzi na stację, kierunek %c", 'A' + direction);

    if (buy_ticket(&ipc, direction, &ticket) == -1)
        log_msg("kasa nieczynna, opuszcza stację");
    else if (ticket.ticket == 0)
        log_msg("nie dostał biletu, opuszcza stację");
    else
        log_msg("ma bilet nr %d na kierunek %c (stanowisko %d)", ticket.ticket,
                'A' + ticket.direction, ticket.cashier);

    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
