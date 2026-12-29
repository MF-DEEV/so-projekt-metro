/* dziecko.h - dziecko poniżej 8 lat jako wątek w procesie opiekuna */
#ifndef METRO_DZIECKO_H
#define METRO_DZIECKO_H

#include <pthread.h>
#include <sys/types.h>

/* Co dziecko ma zrobić; decyzję podejmuje opiekun */
typedef enum {
    CHILD_WAITS,
    CHILD_BOARDS,
    CHILD_LEAVES
} child_state_t;

typedef struct {
    pthread_t thread;
    pthread_mutex_t lock;           /* chroni pola poniżej */
    pthread_cond_t changed;
    pid_t tid;                      /* TID wątku, trafia do rejestru kasy */
    int age;
    child_state_t state;
    int train_id;
} child_t;

/* Uruchamia wątek dziecka i czeka, aż poda swój TID */
void child_start(child_t *child, int age);

/* Przekazuje dziecku decyzję i czeka, aż ją wykona (wątek się kończy) */
void child_finish(child_t *child, child_state_t state, int train_id);

#endif /* METRO_DZIECKO_H */
