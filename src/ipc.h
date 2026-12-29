/*
 * ipc.h - struktury IPC Systemu V wspólne dla wszystkich procesów symulacji.
 *
 * Proces metro tworzy pamięć dzieloną, zestaw semaforów i dwie kolejki
 * komunikatów (ipc_create), a po zakończeniu symulacji je usuwa (ipc_remove).
 * Pozostałe procesy tylko się do nich dołączają (ipc_attach).
 * Klucze powstają przez ftok() z pliku programu metro, więc każdy proces
 * uruchomiony z tego samego katalogu bin/ trafia na te same struktury.
 */
#ifndef METRO_IPC_H
#define METRO_IPC_H

#include "common.h"

#include <stdbool.h>
#include <sys/types.h>
#include <time.h>

/* Numery semaforów w zestawie */
enum {
    SEM_STATE = 0,                  /* wyłączny dostęp do stanu peronu (mutex) */
    SEM_ENTRANCE,                   /* wejścia 1-3: SEM_ENTRANCE + nr wejścia (0..2) */
    SEM_TRACK = SEM_ENTRANCE + ENTRANCES, /* tor przy peronie: jeden pociąg naraz */
    SEM_VIP_ENTRY,                  /* VIP-y z miejscem, które idą do wejścia przed kolejką */
    SEM_VIP_WAIT,                   /* VIP-y czekające na miejsce: SEM_VIP_WAIT + kierunek */
    SEM_SEATS = SEM_VIP_WAIT + 2,   /* wolne miejsca w pociągu: SEM_SEATS + kierunek */
    SEM_BIKES = SEM_SEATS + 2,      /* wolne miejsca na rowery: SEM_BIKES + kierunek */
    SEM_TICKETS = SEM_BIKES + 2,    /* bilety czekające na kontrolę maszynisty */
    SEM_ANNOUNCED,                  /* zawiadowca ogłosił kierunek nadjeżdżającego pociągu */
    SEM_COUNT
};

/* Stan peronu w pamięci dzielonej (zmiany tylko pod semaforem SEM_STATE) */
typedef struct {
    bool train_present;             /* pociąg stoi przy peronie i wpuszcza pasażerów */
    int train_id;                   /* numer pociągu przy peronie (od 1) */
    direction_t direction;          /* kierunek pociągu przy peronie */
    int arriving_id;                /* pociąg czekający na ogłoszenie (0 = żaden) */
    direction_t arriving_dir;       /* kierunek nadjeżdżającego pociągu */
    int passengers;                 /* pasażerowie w pociągu (limit P) */
    int bikes;                      /* rowery w pociągu (limit R) */
    int queue_len[ENTRANCES];       /* liczba osób czekających przy każdym wejściu */
    bool depart_now;                /* polecenie odjazdu bez czekania na koniec T (sygnał 1) */
    bool closed;                    /* dworzec zamknięty (sygnał 2) */
    pid_t dispatcher_pid;           /* PID zawiadowcy, cel poleceń kill */
    int last_ticket;                /* numer ostatniego biletu wydanego przez kasy */
    bool finished;                  /* nie ma już pasażerów, pociągi kończą pracę */
    bool trains_done;               /* wszystkie pociągi skończyły, zawiadowca też kończy */
} station_t;

/* Typy komunikatów do kasy; odpowiedź ma mtype = PID pasażera (zawsze > 3) */
enum {
    KASA_MSG_VIP = 1,               /* rejestracja VIP-a, przed kolejką po bilety */
    KASA_MSG_REQUEST = 2,           /* zakup biletu */
    KASA_MSG_STOP = 3               /* koniec pracy, odbierany po wszystkich zgłoszeniach */
};

/* Zgłoszenie pasażera do kasy */
typedef struct {
    long mtype;                     /* KASA_MSG_VIP, KASA_MSG_REQUEST albo KASA_MSG_STOP */
    pid_t pid;                      /* PID pasażera, na niego przychodzi odpowiedź */
    pid_t child_tid;                /* TID dziecka pod opieką (0 = bez dziecka) */
    direction_t direction;          /* kierunek, na który potrzebny jest bilet */
    bool vip;                       /* VIP ma bilet, kasa go tylko rejestruje */
} kasa_request_t;

/* Odpowiedź kasy: bilet dla pasażera (i dziecka) */
typedef struct {
    long mtype;                     /* PID pasażera */
    int ticket;                     /* numer biletu nadany przez kasę */
    int cashier;                    /* numer stanowiska */
    direction_t direction;          /* kierunek z biletu */
    int people;                     /* osoby na bilecie: 1 albo 2 z dzieckiem */
} kasa_reply_t;

/* Typy komunikatów do maszynisty (niższy typ jest obsługiwany wcześniej) */
enum {
    TRAIN_MSG_VIP = 1,
    TRAIN_MSG_NORMAL = 2
};

/* Bilet okazany maszyniście w wejściu do pociągu */
typedef struct {
    long mtype;                     /* TRAIN_MSG_VIP albo TRAIN_MSG_NORMAL */
    pid_t pid;                      /* PID pasażera */
    int ticket;                     /* numer biletu z kasy */
    direction_t direction;          /* kierunek z biletu */
    int entrance;                   /* wejście, w którym stoi pasażer (0..2) */
    bool bike;                      /* pasażer z rowerem */
    pid_t child_tid;                /* TID dziecka pod opieką (0 = bez dziecka) */
} train_request_t;

/* Decyzja maszynisty */
typedef enum {
    BOARD_OK,
    BOARD_FULL,                     /* brak miejsc, pasażer czeka na kolejny pociąg */
    BOARD_BAD_TICKET,
    BOARD_CLOSED                    /* dworzec zamknięty (sygnał 2) */
} board_result_t;

/* Odpowiedź maszynisty */
typedef struct {
    long mtype;                     /* PID pasażera */
    board_result_t result;
    int train_id;
} train_reply_t;

/* Wartość semaforów miejsc po zamknięciu dworca: przepuszcza wszystkich czekających */
#define SEATS_RELEASE_ALL 30000

/* Rozmiar treści komunikatu dla msgsnd/msgrcv (bez pola mtype) */
#define MSG_SIZE(type) (sizeof(type) - sizeof(long))

/* Identyfikatory struktur IPC jednej symulacji */
typedef struct {
    int shm_id;
    int sem_id;
    int kasa_q;                     /* kolejka pasażer <-> kasa */
    int train_q;                    /* kolejka pasażer <-> maszynista */
    station_t *station;             /* stan peronu dołączony do przestrzeni procesu */
} ipc_t;

/* Ścieżka programu name z katalogu bieżącego programu (metro to plik bazowy dla ftok) */
void program_path(const char *name, char *buf, size_t size);

/*
 * Tworzy wszystkie struktury IPC z prawami PERM_OWNER i ustawia wartości
 * początkowe semaforów. Gdy struktury z poprzedniego uruchomienia nadal
 * istnieją, wypisuje podpowiedź (make ipc-clean) i kończy proces.
 * Przy błędzie w połowie usuwa to, co zdążyło powstać.
 */
void ipc_create(ipc_t *ipc);

/* Dołącza proces do struktur utworzonych wcześniej przez metro */
void ipc_attach(ipc_t *ipc);

/* Odłącza pamięć dzieloną od procesu (struktury dalej istnieją) */
void ipc_detach(ipc_t *ipc);

/* Usuwa wszystkie struktury IPC; bezpieczne do wywołania wielokrotnie */
void ipc_remove(ipc_t *ipc);

/*
 * Zmienia wartość semafora num o delta (semop z SEM_UNDO dla mutexu stanu, wejść,
 * toru i liczników VIP-ów, żeby nagłe zakończenie procesu nie zostawiło ich zamkniętych).
 * Zwraca 0 przy sukcesie i -1, gdy operacja się nie wykonała; errno mówi dlaczego:
 *   EINTR         - czekanie przerwał sygnał (np. polecenie zawiadowcy), wywołujący
 *                   sprawdza swoje flagi i zwykle ponawia operację,
 *   EIDRM, EINVAL - struktury zostały usunięte, proces powinien kończyć pracę.
 * Inne błędy są krytyczne.
 */
int ipc_sem_op(const ipc_t *ipc, int num, int delta);

/* Skróty dla zajęcia i zwolnienia semafora */
#define ipc_sem_wait(ipc, num) ipc_sem_op((ipc), (num), -1)
#define ipc_sem_post(ipc, num) ipc_sem_op((ipc), (num), +1)

/* Zajmuje semafor mimo przerwań sygnałami; -1 gdy struktury zostały usunięte */
int ipc_sem_take(const ipc_t *ipc, int num);

/* Sprawdza, czy dworzec jest zamknięty: 1 = tak, 0 = nie, -1 gdy IPC usunięto */
int ipc_is_closed(const ipc_t *ipc);

/* Budzi zawiadowcę sygnałem SIG_PLATFORM; wywoływać pod SEM_STATE */
void ipc_wake_dispatcher(const ipc_t *ipc);

/* Zajmuje semafor najpóźniej do deadline (CLOCK_MONOTONIC); -1 i EAGAIN po czasie */
int ipc_sem_take_until(const ipc_t *ipc, int num, const struct timespec *deadline);

/* Czeka na people miejsc naraz w danym kierunku, VIP przed innymi; -1 gdy IPC usunięto */
int ipc_take_seat(const ipc_t *ipc, direction_t direction, int people, bool bike, bool vip);

/* Zajmuje wejście, zwykły pasażer przepuszcza VIP-y; -1 gdy IPC usunięto */
int ipc_take_entrance(const ipc_t *ipc, int entrance, bool vip);

/* Ustawia wartość semafora */
void ipc_sem_set(const ipc_t *ipc, int num, int value);

#endif /* METRO_IPC_H */
