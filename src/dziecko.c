/* dziecko.c - wątek dziecka: czeka na decyzję opiekuna, wsiada albo wychodzi razem z nim */
#include "dziecko.h"

#include "errors.h"
#include "log.h"

#include <errno.h>
#include <unistd.h>

/* Funkcje pthread zwracają kod błędu zamiast ustawiać errno */
static void check_thread(int rc, const char *where)
{
    if (rc == 0) return;
    errno = rc;
    error_report(ERR_FATAL, where);
}

static void *child_main(void *arg)
{
    child_t *child = arg;

    check_thread(pthread_mutex_lock(&child->lock), "pthread_mutex_lock");
    child->tid = gettid();
    check_thread(pthread_cond_signal(&child->changed), "pthread_cond_signal");
    while (child->state == CHILD_WAITS)
        check_thread(pthread_cond_wait(&child->changed, &child->lock), "pthread_cond_wait");

    if (child->state == CHILD_BOARDS)
        log_msg("dziecko TID %d (wiek %d) wchodzi z opiekunem do pociągu %d", (int)child->tid, child->age,
                child->train_id);
    else
        log_msg("dziecko TID %d (wiek %d) wychodzi z opiekunem", (int)child->tid, child->age);
    check_thread(pthread_mutex_unlock(&child->lock), "pthread_mutex_unlock");
    return NULL;
}

void child_start(child_t *child, int age)
{
    *child = (child_t){ .age = age, .state = CHILD_WAITS };
    check_thread(pthread_mutex_init(&child->lock, NULL), "pthread_mutex_init");
    check_thread(pthread_cond_init(&child->changed, NULL), "pthread_cond_init");
    check_thread(pthread_create(&child->thread, NULL, child_main, child), "pthread_create");

    check_thread(pthread_mutex_lock(&child->lock), "pthread_mutex_lock");
    while (child->tid == 0)
        check_thread(pthread_cond_wait(&child->changed, &child->lock), "pthread_cond_wait");
    check_thread(pthread_mutex_unlock(&child->lock), "pthread_mutex_unlock");
}

void child_finish(child_t *child, child_state_t state, int train_id)
{
    check_thread(pthread_mutex_lock(&child->lock), "pthread_mutex_lock");
    child->state = state;
    child->train_id = train_id;
    check_thread(pthread_cond_signal(&child->changed), "pthread_cond_signal");
    check_thread(pthread_mutex_unlock(&child->lock), "pthread_mutex_unlock");

    check_thread(pthread_join(child->thread, NULL), "pthread_join");
    check_thread(pthread_cond_destroy(&child->changed), "pthread_cond_destroy");
    check_thread(pthread_mutex_destroy(&child->lock), "pthread_mutex_destroy");
}
