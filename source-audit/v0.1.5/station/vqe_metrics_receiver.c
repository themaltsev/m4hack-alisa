/* Explicit, time-bounded local test receiver. No audio data accepted. */
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <poll.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <errno.h>
#include "vqe_metrics.h"
static double db(double power, unsigned n) {
    if (!n || !(power>0) || !isfinite(power)) return -120.;
    double result=10.*log10(power/n);
    return result < -120. ? -120. : result;
}
int main(int argc,char **argv) {
    if(argc!=3) {fprintf(stderr,"usage: vqe-metrics-receiver PRIVATE_SOCKET SECONDS (1..180)\n");return 2;}
    char *end; long duration=strtol(argv[2],&end,10);
    if(*end || duration<1 || duration>180) return 2;
    struct sockaddr_un a={.sun_family=AF_UNIX};
    if(strlen(argv[1])>=sizeof(a.sun_path))return 2;
    strcpy(a.sun_path,argv[1]);
    umask(077);
    int fd=socket(AF_UNIX,SOCK_DGRAM|SOCK_CLOEXEC,0);
    if(fd<0 || bind(fd,(struct sockaddr*)&a,sizeof(a))<0){perror("bind");return 1;}
    struct timespec start,now;
    if(clock_gettime(CLOCK_MONOTONIC,&start)<0)return 1;
    for(;;){
        if(clock_gettime(CLOCK_MONOTONIC,&now)<0 || now.tv_sec-start.tv_sec>=duration)break;
        struct pollfd p={.fd=fd,.events=POLLIN};
        int ready=poll(&p,1,100);
        if(ready<0 && errno!=EINTR)break;
        if(ready<=0)continue;
        struct m4_vqe_metrics d;
        ssize_t n=recv(fd,&d,sizeof(d),MSG_TRUNC);
        if(n!=(ssize_t)sizeof(d)||d.revision!=1||!d.calls||!isfinite(d.float_power)||
           !isfinite(d.float_peak)||!isfinite(d.pcm_power)||!isfinite(d.pcm_peak))continue;
        printf("{\"kind\":\"vqe_source\",\"revision\":1,\"pid\":%u,\"seq\":%u,"
          "\"start_sec\":%u,\"start_nsec\":%u,\"end_sec\":%u,\"end_nsec\":%u,"
          "\"calls\":%u,\"errors\":%u,\"invalid_blocks\":%u,\"samples\":%u,"
          "\"finite_samples\":%u,\"nonfinite_samples\":%u,\"datagrams\":%u,"
          "\"sent_samples\":%u,\"failed_samples\":%u,\"send_errors\":%u,"
          "\"eagain\":%u,\"enoent\":%u,\"other_errors\":%u,\"clipped\":%u,"
          "\"engine_changes\":%u,\"min_frames\":%u,\"max_frames\":%u,"
          "\"max_gap_us\":%u,\"gap_overflow\":%u,\"full_packets\":%u,\"partial_packets\":%u,"
          "\"float_rms_dbfs\":%.6f,\"float_peak_dbfs\":%.6f,"
          "\"pcm_rms_dbfs\":%.6f,\"pcm_peak_dbfs\":%.6f}\n",
          d.pid,d.sequence,d.start_sec,d.start_nsec,d.end_sec,d.end_nsec,
          d.calls,d.errors,d.invalid_blocks,d.samples,d.finite_samples,d.nonfinite_samples,
          d.datagrams,d.sent_samples,d.failed_samples,d.send_errors,d.eagain,d.enoent,d.other_errors,
          d.clipped,d.engine_changes,d.min_frames,d.max_frames,d.max_gap_us,d.gap_overflow,
          d.full_packets,d.partial_packets,db(d.float_power,d.finite_samples),
          db(d.float_peak*d.float_peak,1),db(d.pcm_power,d.samples),db(d.pcm_peak*d.pcm_peak,1));
        fflush(stdout);
    }
    close(fd);unlink(a.sun_path);return 0;
}
