/* kasa.c - stanowisko kasowe: sprzedaje bilety na kierunek A lub B i rejestruje wchodzących */
#include "common.h"
#include "errors.h"
#include "ipc.h"
#include "log.h"
#include "params.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/msg.h>
#include <unistd.h>

/* Odczytuje numer stanowiska z argumentu (1..PARAM_MAX_CASHIERS) */
static int parse_cashier(int argc, char *argv[])
{
    char *end;
    long nr;

    if (argc < 2) error_message(ERR_FATAL, "brak numeru stanowiska");
    errno = 0;
    nr = strtol(argv[1], &end, 10);
    if (errno != 0 || *end != '\0' || end == argv[1] || nr < 1 || nr > PARAM_MAX_CASHIERS)
        error_message(ERR_FATAL, "niepoprawny numer stanowiska: %s", argv[1]);
    return (int)nr;
}

/* Nadaje numer biletu i wpisuje osobę do rejestru; 0 = dworzec zamknięty, -1 gdy IPC zniknęło */
static int register_entry(const ipc_t *ipc, const kasa_request_t *req, int cashier, int reg_fd)
{
    char child[48] = "";
    int ticket = 0;

    if (req->child_tid > 0) snprintf(child, sizeof(child), " + dziecko TID %d", (int)req->child_tid);
    if (ipc_sem_take(ipc, SEM_STATE) == -1) return -1;
    if (!ipc->station->closed) {
        ticket = ++ipc->station->last_ticket;
        log_to_fd(reg_fd, "stanowisko %d: wejście PID %d%s, bilet nr %d, kierunek %c%s", cashier,
                  (int)req->pid, child, ticket, 'A' + req->direction,
                  req->vip ? ", VIP (bilet wykupiony wcześniej, bez opłaty)" : "");
    }
    ipc_sem_post(ipc, SEM_STATE);
    return ticket;
}

/* Wysyła odpowiedź do pasażera; -1 gdy kolejka została usunięta */
static int send_reply(const ipc_t *ipc, const kasa_reply_t *reply)
{
    while (msgsnd(ipc->kasa_q, reply, MSG_SIZE(kasa_reply_t), 0) == -1) {
        if (errno == EINTR) continue;
        if (errno == EIDRM || errno == EINVAL) return -1;
        error_report(ERR_FATAL, "msgsnd odpowiedź kasy");
    }
    return 0;
}

/* Obsługuje jedno zgłoszenie: bilet, wpis w rejestrze i odpowiedź; -1 gdy IPC zniknęło */
static int serve(const ipc_t *ipc, const kasa_request_t *req, int cashier, int reg_fd)
{
    kasa_reply_t reply = {
        .mtype = req->pid,
        .cashier = cashier,
        .direction = req->direction,
        .people = req->child_tid > 0 ? 2 : 1,
    };

    if (req->direction != DIR_A && req->direction != DIR_B) {
        log_msg("odmowa: pasażer %d podał nieznany kierunek %d", (int)req->pid, (int)req->direction);
        reply.ticket = 0;
        return send_reply(ipc, &reply);
    }

    reply.ticket = register_entry(ipc, req, cashier, reg_fd);
    if (reply.ticket == -1) return -1;
    if (reply.ticket == 0) {
        log_msg("dworzec zamknięty, pasażer %d nie wchodzi", (int)req->pid);
        return send_reply(ipc, &reply);
    }

    log_msg("%s nr %d (kierunek %c, osób: %d) dla pasażera %d",
            req->vip ? "rejestracja VIP-a, bilet" : "sprzedany bilet", reply.ticket,
            'A' + req->direction, reply.people, (int)req->pid);
    return send_reply(ipc, &reply);
}

int main(int argc, char *argv[])
{
    ipc_t ipc;
    int cashier;
    int reg_fd;
    int served = 0;

    log_init(LOG_MAIN_FILE, "kasa", COLOR_GREEN);
    cashier = parse_cashier(argc, argv);
    ipc_attach(&ipc);
    reg_fd = (int)CHECK(open(LOG_KASA_FILE, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, PERM_OWNER),
                        "open " LOG_KASA_FILE);
    log_msg("start (nr %d)", cashier);

    /* msgrcv z typem -KASA_MSG_STOP: najpierw zgłoszenia (typ 1), polecenie końca na końcu */
    for (;;) {
        kasa_request_t req;

        if (msgrcv(ipc.kasa_q, &req, MSG_SIZE(kasa_request_t), -KASA_MSG_STOP, 0) == -1) {
            if (errno == EINTR) continue;
            if (errno == EIDRM || errno == EINVAL) break;
            error_report(ERR_FATAL, "msgrcv kasa");
        }
        if (req.mtype == KASA_MSG_STOP) break;
        if (serve(&ipc, &req, cashier, reg_fd) == -1) break;
        served++;
    }

    log_msg("koniec (nr %d, obsłużone zgłoszenia: %d)", cashier, served);
    if (close(reg_fd) == -1) error_report(ERR_WARN, "close " LOG_KASA_FILE);
    ipc_detach(&ipc);
    log_close();
    return EXIT_SUCCESS;
}
