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

/* Numery semaforów w zestawie */
enum {
    SEM_STATE = 0,                  /* wyłączny dostęp do stanu peronu (mutex) */
    SEM_ENTRANCE,                   /* wejścia 1-3: SEM_ENTRANCE + nr wejścia (0..2) */
    SEM_TRACK = SEM_ENTRANCE + ENTRANCES, /* tor przy peronie: jeden pociąg naraz */
    SEM_BOARDING,                   /* bramka wsiadania otwierana przez maszynistę */
    SEM_COUNT
};

/* Stan peronu w pamięci dzielonej (zmiany tylko pod semaforem SEM_STATE) */
typedef struct {
    bool train_present;             /* czy pociąg stoi przy peronie */
    int train_id;                   /* numer pociągu przy peronie (od 1) */
    direction_t direction;          /* kierunek pociągu przy peronie */
    int passengers;                 /* pasażerowie w pociągu (limit P) */
    int bikes;                      /* rowery w pociągu (limit R) */
    int queue_len[ENTRANCES];       /* liczba osób czekających przy każdym wejściu */
    bool closed;                    /* dworzec zamknięty (sygnał 2) */
    pid_t dispatcher_pid;           /* PID zawiadowcy, cel poleceń kill */
} station_t;

/* Identyfikatory struktur IPC jednej symulacji */
typedef struct {
    int shm_id;
    int sem_id;
    int kasa_q;                     /* kolejka pasażer <-> kasa */
    int train_q;                    /* kolejka pasażer <-> maszynista */
    station_t *station;             /* stan peronu dołączony do przestrzeni procesu */
} ipc_t;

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
 * Zmienia wartość semafora num o delta (semop z SEM_UNDO dla mutexu stanu,
 * żeby nagłe zakończenie procesu nie zostawiło go zamkniętego).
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

#endif /* METRO_IPC_H */
