#define _POSIX_C_SOURCE 200809L
#include "tempo/trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
static double now(void) { struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9; }
int main(int argc,char **argv)
{
    unsigned n=argc>1?(unsigned)strtoul(argv[1],NULL,10):10000;
    tempo_subscription_t *subs=calloc(n,sizeof(*subs));if(!subs || !n)return 2;
    for(unsigned i=0;i<n;i++)subs[i]=(tempo_subscription_t){.participant_id=i,.type=TEMPO_EV_MMIO_WRITE,.flags=TEMPO_SUB_OBSERVE};
    tempo_trace_config_t cfg={.capacity=16,.overwrite=true};tempo_trace_t *trace=tempo_trace_new(&cfg);if(!trace)return 2;
    double setup=now();tempo_trace_set_subscriptions(trace,subs,n);setup=now()-setup;
    double start=now();
    for(unsigned i=0;i<50000;i++)tempo_trace_emit(trace,i,0,n-1,TEMPO_EV_MMIO_WRITE,TEMPO_EVF_OBSERVE,0,i,0);
    double elapsed=now()-start;
    if(tempo_trace_total(trace)!=50000 || tempo_trace_count(trace)!=16)return 1;
    printf("{\"clauses\":%u,\"events\":50000,\"setup_seconds\":%.9f,\"run_seconds\":%.9f,\"retained\":16,\"dropped\":%llu}\n",n,setup,elapsed,(unsigned long long)tempo_trace_dropped(trace));
    tempo_trace_free(trace);free(subs);return 0;
}
