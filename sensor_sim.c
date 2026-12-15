#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "aegis_proto.h"

static atomic_int running = 1;
static void *stress(void *arg) {
    (void)arg;
    struct sched_param param = { .sched_priority = 8 };
    int err = pthread_setschedparam(pthread_self(), SCHED_OTHER, &param);
    if (err) { fprintf(stderr, "stress priority: %s\n", strerror(err)); exit(1); }
    volatile uint64_t sink = 1;
    while (atomic_load(&running)) {
        for (int i = 0; i < 10000; ++i) sink = sink * 1664525 + 1013904223;
    }
    return NULL;
}
static uint64_t failsafe_reads;
static ssize_t read_frame(int fd, can_frame_t *frame) {
    ssize_t n;
    while ((n = read(fd, frame, sizeof(*frame))) == sizeof(*frame)) {
        if (frame->can_id == CAN_ID_BRAKE_ACTUATOR && frame->dlc == 1 && frame->data[0] == 50) {
            failsafe_reads++;
            continue;
        }
        return n;
    }
    return n;
}
static int number(const char *s, int max) {
    char *end; long n = strtol(s, &end, 10);
    if (!*s || *end || n < 0 || n > max) { fprintf(stderr, "Invalid number: %s\n", s); exit(2); }
    return (int)n;
}
int main(int argc, char **argv) {
    int threads = 0, samples = 200;
    const char *fault = "none";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--stress") && i + 1 < argc) threads = number(argv[++i], 32);
        else if (!strcmp(argv[i], "--samples") && i + 1 < argc) samples = number(argv[++i], 1000000);
        else if (!strcmp(argv[i], "--fault") && i + 1 < argc) fault = argv[++i];
        else { fprintf(stderr, "Usage: sensor_sim [--stress 0..32] [--samples N] [--fault none|dropout|malformed]\n"); return 2; }
    }
    if (strcmp(fault, "none") && strcmp(fault, "dropout") && strcmp(fault, "malformed")) return 2;
    struct sched_param param = { .sched_priority = 50 };
    if (sched_setscheduler(0, SCHED_FIFO, &param) == -1) { perror("sensor FIFO 50"); return 1; }
    int fd = open(VCAN_DEV_PATH, O_RDWR), coid = name_open(AEB_SERVER_NAME, 0);
    if (fd < 0 || coid < 0) { perror("connect"); return 1; }
    struct vcan_stats before, stats;
    can_frame_t pending;
    if (read_frame(fd, &pending) != 0) return 1;
    failsafe_reads = 0;
    if (devctl(fd, IOCTL_VCAN_GET_STATS, &before, sizeof(before), NULL)) return 1;
    pthread_t tids[32];
    pthread_attr_t attr;
    int err = pthread_attr_init(&attr);
    struct sched_param background = { .sched_priority = 8 };
    if (!err) err = pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    if (!err) err = pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
    if (!err) err = pthread_attr_setschedparam(&attr, &background);
    if (err) { fprintf(stderr, "stress attributes: %s\n", strerror(err)); return 1; }
    for (int i = 0; i < threads; ++i) {
        int err = pthread_create(&tids[i], &attr, stress, NULL);
        if (err) { fprintf(stderr, "pthread_create: %s\n", strerror(err)); return 1; }
    }
    pthread_attr_destroy(&attr);
    struct timespec deadline;
    clock_gettime(CLOCK_MONOTONIC, &deadline);
    uint64_t accepted = 0, rejected = 0, dropouts = 0;
    for (int step = 0; step < samples; ++step) {
        unsigned dist = 4500 - (step % 36) * 120;
        unsigned speed = 95;
        if (!strcmp(fault, "dropout") && step % 40 >= 20 && step % 40 < 30) {
            dropouts++;
            printf("{\"event\":\"dropout\",\"step\":%d,\"stress\":%d}\n", step, threads);
        } else {
            can_frame_t frame = { .can_id = CAN_ID_RADAR_OBSTACLE, .dlc = 4,
                .data = {dist >> 8, dist & 255, speed >> 8, speed & 255} };
            int malformed = !strcmp(fault, "malformed") && step % 10 == 0;
            if (malformed) frame.dlc = 9;
            ssize_t n = write(fd, &frame, sizeof(frame));
            if (malformed) {
                if (n != -1 || errno != EINVAL) { fprintf(stderr, "Malformed frame accepted\n"); return 1; }
                rejected++;
                printf("{\"event\":\"rejected\",\"step\":%d}\n", step);
            } else {
                if (n != sizeof(frame) || read_frame(fd, &frame) != sizeof(frame) || frame.can_id != CAN_ID_RADAR_OBSTACLE) return 1;
                aeb_msg_t msg = { .type = MSG_TYPE_CAN_FRAME, .frame = frame };
                aeb_reply_t rep;
                if (MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep)) == -1) { perror("MsgSend"); return 1; }
                if (read_frame(fd, &frame) != sizeof(frame) || frame.can_id != CAN_ID_BRAKE_ACTUATOR || frame.dlc != 1 || frame.data[0] != rep.brake_pressure_pct) {
                    fprintf(stderr, "Actuator read-back mismatch\n"); return 1;
                }
                accepted++;
                if (devctl(fd, IOCTL_VCAN_GET_STATS, &stats, sizeof(stats), NULL)) return 1;
                printf("{\"event\":\"sample\",\"step\":%d,\"stress\":%d,\"dist_cm\":%u,\"speed_kmh\":%u,\"aeb\":%u,\"brake_pct\":%u,\"lat_us\":%.3f,\"tx\":%llu,\"rx\":%llu,\"dropped\":%llu,\"rejected\":%llu,\"watchdog_tripped\":%u,\"watchdog_trips\":%llu}\n",
                    step, threads, rep.distance_cm, rep.speed_kmh, rep.aeb_engaged, rep.brake_pressure_pct,
                    rep.last_latency_ns / 1000.0, (unsigned long long)stats.tx_frames,
                    (unsigned long long)stats.rx_frames, (unsigned long long)stats.dropped_frames,
                    (unsigned long long)stats.rejected_frames, rep.watchdog_tripped,
                    (unsigned long long)rep.watchdog_trips);
            }
        }
        aeb_msg_t query = { .type = MSG_TYPE_GET_TELEMETRY };
        aeb_reply_t status;
        if (MsgSend(coid, &query, sizeof(query), &status, sizeof(status)) == -1) return 1;
        if (read_frame(fd, &pending) != 0) return 1;
        printf("{\"event\":\"watchdog\",\"step\":%d,\"watchdog_tripped\":%u,\"watchdog_trips\":%llu,\"watchdog_age_ms\":%.3f,\"brake_pct\":%u}\n",
            step, status.watchdog_tripped, (unsigned long long)status.watchdog_trips,
            status.watchdog_age_ns / 1000000.0, status.brake_pressure_pct);
        fflush(stdout);
        deadline.tv_nsec += 50000000;
        if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL);
    }
    atomic_store(&running, 0);
    for (int i = 0; i < threads; ++i) pthread_join(tids[i], NULL);
    if (read_frame(fd, &pending) != 0) return 1;
    if (devctl(fd, IOCTL_VCAN_GET_STATS, &stats, sizeof(stats), NULL)) return 1;
    int ok = stats.tx_frames - before.tx_frames == accepted * 2 + failsafe_reads &&
             stats.rx_frames - before.rx_frames == accepted * 2 + failsafe_reads &&
             stats.rejected_frames - before.rejected_frames == rejected &&
             stats.dropped_frames == before.dropped_frames;
    printf("{\"event\":\"summary\",\"accepted\":%llu,\"rejected\":%llu,\"dropouts\":%llu,\"failsafe_frames\":%llu,\"stats_ok\":%s}\n",
        (unsigned long long)accepted, (unsigned long long)rejected, (unsigned long long)dropouts,
        (unsigned long long)failsafe_reads, ok ? "true" : "false");
    name_close(coid); close(fd);
    return ok ? 0 : 1;
}
