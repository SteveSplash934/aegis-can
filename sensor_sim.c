#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "aegis_proto.h"

static volatile int run_stress = 0;

void *cpu_stress_worker(void *arg) {
    (void)arg;
    volatile uint64_t sink = 0;
    while (1) {
        if (run_stress) {
            for (int i = 0; i < 100000; i++) sink += (uint64_t)i * 2654435761ULL;
        } else {
            usleep(10000);
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    int stress_threads = (argc > 1) ? atoi(argv[1]) : 0;
    if (stress_threads > 0) {
        run_stress = 1;
        for (int i = 0; i < stress_threads; i++) {
            pthread_t tid;
            pthread_create(&tid, NULL, cpu_stress_worker, NULL);
            pthread_detach(tid);
        }
        printf("[sensor_sim] Spawned %d background CPU stress threads\n", stress_threads);
    }

    int fd = open(VCAN_DEV_PATH, O_RDWR);
    if (fd < 0) { perror("open /dev/vcan0"); return EXIT_FAILURE; }

    int coid = name_open(AEB_SERVER_NAME, 0);
    if (coid < 0) { perror("name_open aegis_aeb_ctrl"); return EXIT_FAILURE; }

    uint16_t dist = 4500;
    uint16_t speed = 95;
    int step = 0;

    while (1) {
        // Simulate approaching obstacle every ~40 cycles
        dist = (dist > 400) ? (dist - 120) : 4500;

        can_frame_t tx = {
            .can_id = CAN_ID_RADAR_OBSTACLE,
            .dlc = 4,
            .data = { (uint8_t)(dist >> 8), (uint8_t)(dist & 0xFF),
                      (uint8_t)(speed >> 8), (uint8_t)(speed & 0xFF) }
        };

        // 1. Write frame into custom /dev/vcan0 driver
        write(fd, &tx, sizeof(tx));

        // 2. Read timestamped CAN frame from /dev/vcan0
        can_frame_t rx;
        if (read(fd, &rx, sizeof(rx)) == sizeof(rx)) {
            aeb_msg_t msg = { .type = MSG_TYPE_CAN_FRAME, .frame = rx };
            aeb_reply_t rep;
            // 3. Synchronous QNX MsgSend to SCHED_FIFO AEB controller
            if (MsgSend(coid, &msg, sizeof(msg), &rep, sizeof(rep)) == 0) {
                if (step % 5 == 0 || rep.aeb_engaged) {
                    printf("{\"cycle\":%llu,\"dist_cm\":%u,\"speed_kmh\":%u,\"aeb\":%u,\"brake_pct\":%u,\"lat_us\":%.2f,\"min_us\":%.2f,\"max_us\":%.2f,\"trips\":%llu}\n",
                           (unsigned long long)rep.total_cycles,
                           rep.distance_cm, rep.speed_kmh,
                           rep.aeb_engaged, rep.brake_pressure_pct,
                           rep.last_latency_ns / 1000.0,
                           rep.min_latency_ns / 1000.0,
                           rep.max_latency_ns / 1000.0,
                           (unsigned long long)rep.hazard_trips);
                    fflush(stdout);
                }
            }
        }
        step++;
        usleep(50000); // 20 Hz sensor loop
    }
    return EXIT_SUCCESS;
}
