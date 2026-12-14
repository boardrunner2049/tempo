#ifndef TEMPO_TRANSPORT_WAIT_H
#define TEMPO_TRANSPORT_WAIT_H
#include <stdint.h>
#include <time.h>
/* Host watchdog only. Never used to construct a simulated tag or grant. */
static uint64_t transport_wall_ms(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC,&now)<0) return UINT64_MAX;
    return (uint64_t)now.tv_sec*1000+(uint64_t)now.tv_nsec/1000000;
}
static void transport_pause(void)
{
    struct timespec pause={.tv_nsec=1000000};
    nanosleep(&pause,NULL);
}
#endif
