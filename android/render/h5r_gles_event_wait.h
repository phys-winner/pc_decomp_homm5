/* Completion notification shares the queue's game condition, but has its own
 * waiter count. The caller has already released the guest machine. */
static unsigned h5q_event_waiting; /* waiter count, protected by h5q_lock */
/* Completion, failure, refusal and reissue all signal the waiter, so the deadline is only a safety net: 1 ms made the game
 * ask, sleep and take the machine again 17 times in a map frame that waits for the GPU. */
#define H5Q_EVENT_WAIT_NS (h5q_batch ? 8000000 : 1000000)
static void h5q_event_signal(void)
{
    pthread_mutex_lock(&h5q_lock);
    if (h5q_event_waiting) pthread_cond_broadcast(&h5q_to_game);
    pthread_mutex_unlock(&h5q_lock);
}
static void h5q_event_wait_status(_Atomic uint64_t *completed, _Atomic uint64_t *failed,
    _Atomic uint64_t *armed, _Atomic uint64_t *refused, uint64_t generation)
{
    struct timespec deadline;
    clock_gettime(h5q_game_clock, &deadline); /* Monotonic when supported, like the worker. */
    deadline.tv_nsec += H5Q_EVENT_WAIT_NS;
    if (deadline.tv_nsec >= 1000000000) { ++deadline.tv_sec; deadline.tv_nsec -= 1000000000; }
    pthread_mutex_lock(&h5q_lock);
    ++h5q_event_waiting;
    /* Register before checking: publication cannot slip between this check and
     * the atomic mutex release inside cond_wait. Spurious queue wakes recheck. */
    int was_armed = 0;
    while (atomic_load_explicit(completed, memory_order_acquire) < generation &&
           atomic_load_explicit(failed, memory_order_acquire) < generation &&
           atomic_load_explicit(refused, memory_order_acquire) != generation) {
        if (atomic_load_explicit(armed, memory_order_acquire) == generation) was_armed = 1;
        else if (was_armed) break; /* Cancel/reissue after an observed handover. */
        if (pthread_cond_timedwait(&h5q_to_game, &h5q_lock, &deadline) == ETIMEDOUT) break;
    }
    --h5q_event_waiting;
    pthread_mutex_unlock(&h5q_lock);
}
/* How long the idle worker may stay in the driver for a watched event. */
static uint64_t h5q_event_idle_timeout(unsigned geometry_frames)
{
    if (!h5q_batch || geometry_frames) return 500000;
    pthread_mutex_lock(&h5q_lock);
    unsigned waiting = h5q_event_waiting;
    pthread_mutex_unlock(&h5q_lock);
    return waiting ? 8000000 : 500000;
}
