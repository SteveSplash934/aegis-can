#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include "aegis_proto.h"

int main(void) {
    struct sched_param param = { .sched_priority = 62 };
    if (sched_setscheduler(0, SCHED_FIFO, &param) == -1) {
        perror("sched_setscheduler"); return EXIT_FAILURE;
    }
    int fd = open(VCAN_DEV_PATH, O_RDWR);
    if (fd < 0) { perror("open vcan"); return EXIT_FAILURE; }
    name_attach_t *attach = name_attach(NULL, AEB_SERVER_NAME, 0);
    if (!attach) { perror("name_attach"); return EXIT_FAILURE; }
    aeb_reply_t state = { .min_latency_ns = UINT64_MAX };
    fprintf(stderr, "AEB online: SCHED_FIFO priority 62, CLOCK_MONOTONIC\n");
    for (;;) {
        union { aeb_msg_t msg; struct _pulse pulse; } in = {0};
        struct _msg_info info;
        int rcvid = MsgReceive(attach->chid, &in, sizeof(in), &info);
        if (rcvid < 0) { if (errno == EINTR) continue; perror("MsgReceive"); return 1; }
        if (!rcvid) {
            if (in.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(in.pulse.scoid);
            continue;
        }
        if (in.msg.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (in.msg.type == MSG_TYPE_GET_TELEMETRY) {
            MsgReply(rcvid, EOK, &state, sizeof(state)); continue;
        }
        if (in.msg.type != MSG_TYPE_CAN_FRAME || info.msglen != sizeof(aeb_msg_t) ||
            in.msg.frame.can_id != CAN_ID_RADAR_OBSTACLE || in.msg.frame.dlc != 4) {
            MsgError(rcvid, EINVAL); continue;
        }
        uint64_t start = in.msg.frame.ingress_ns, now = monotonic_ns();
        if (!start || now < start) { MsgError(rcvid, ERANGE); continue; }
        state.distance_cm = (uint16_t)(in.msg.frame.data[0] << 8 | in.msg.frame.data[1]);
        state.speed_kmh = (uint16_t)(in.msg.frame.data[2] << 8 | in.msg.frame.data[3]);
        int engaged = state.distance_cm < 1200 && state.speed_kmh > 20;
        if (engaged && !state.aeb_engaged) state.hazard_trips++;
        state.aeb_engaged = engaged;
        state.brake_pressure_pct = engaged ? 100 : 0;
        can_frame_t brake = { .can_id = CAN_ID_BRAKE_ACTUATOR, .dlc = 1,
                              .data = { state.brake_pressure_pct } };
        if (write(fd, &brake, sizeof(brake)) != sizeof(brake)) { MsgError(rcvid, EIO); continue; }
        now = monotonic_ns();
        if (now < start) { MsgError(rcvid, ERANGE); continue; }
        state.last_latency_ns = now - start;
        if (state.last_latency_ns < state.min_latency_ns) state.min_latency_ns = state.last_latency_ns;
        if (state.last_latency_ns > state.max_latency_ns) state.max_latency_ns = state.last_latency_ns;
        state.total_cycles++;
        MsgReply(rcvid, EOK, &state, sizeof(state));
    }
}
