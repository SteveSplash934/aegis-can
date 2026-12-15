#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/syspage.h>
#include "aegis_proto.h"

int main(void) {
    struct sched_param param;
    param.sched_priority = 62;
    if (sched_setscheduler(0, SCHED_FIFO, &param) == -1) {
        perror("sched_setscheduler (run as root)");
    }

    name_attach_t *attach = name_attach(NULL, AEB_SERVER_NAME, 0);
    if (!attach) { perror("name_attach"); return EXIT_FAILURE; }

    uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    aeb_reply_t state = {
        .aeb_engaged = 0,
        .brake_pressure_pct = 0,
        .distance_cm = 5000,
        .speed_kmh = 80,
        .min_latency_ns = UINT64_MAX
    };

    printf("[aeb_controller] Online (SCHED_FIFO prio=62, cps=%llu)\n",
           (unsigned long long)cps);
    fflush(stdout);

    aeb_msg_t msg;
    while (1) {
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) continue;
        if (rcvid == 0) continue; // Ignore system pulses

        if (msg.type == MSG_TYPE_CAN_FRAME) {
            uint64_t now = ClockCycles();
            uint64_t delta_cycles = (now > msg.frame.tx_cycles) ? (now - msg.frame.tx_cycles) : 1;
            uint64_t lat_ns = (delta_cycles * 1000000000ULL) / cps;

            if (msg.frame.can_id == CAN_ID_RADAR_OBSTACLE) {
                uint16_t dist = (uint16_t)(msg.frame.data[0] << 8 | msg.frame.data[1]);
                uint16_t spd  = (uint16_t)(msg.frame.data[2] << 8 | msg.frame.data[3]);
                state.distance_cm = dist;
                state.speed_kmh   = spd;

                // Deterministic AEB cutoff: < 1200 cm (12m) at speed > 20 km/h
                if (dist < 1200 && spd > 20) {
                    if (!state.aeb_engaged) state.hazard_trips++;
                    state.aeb_engaged = 1;
                    state.brake_pressure_pct = 100;
                } else {
                    state.aeb_engaged = 0;
                    state.brake_pressure_pct = 0;
                }
            }

            state.last_latency_ns = lat_ns;
            if (lat_ns < state.min_latency_ns) state.min_latency_ns = lat_ns;
            if (lat_ns > state.max_latency_ns) state.max_latency_ns = lat_ns;
            state.total_cycles++;
        }

        MsgReply(rcvid, 0, &state, sizeof(state));
    }
    return EXIT_SUCCESS;
}
