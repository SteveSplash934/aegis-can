#ifndef AEGIS_PROTO_H
#define AEGIS_PROTO_H

#include <stdint.h>
#include <time.h>

static inline uint64_t monotonic_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == -1) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}
#include <devctl.h>
#include <sys/iomsg.h>

#define VCAN_DEV_PATH "/dev/vcan0"
#define AEB_SERVER_NAME "aegis_aeb_ctrl"
#define AEB_WATCHDOG_NS 150000000ULL

#define CAN_ID_RADAR_OBSTACLE  0x101
#define CAN_ID_WHEEL_SPEED     0x102
#define CAN_ID_BRAKE_ACTUATOR  0x080

#define IOCTL_VCAN_GET_STATS   __DIOF(_DCMD_MISC, 1, struct vcan_stats)
#define IOCTL_VCAN_RESET_STATS __DION(_DCMD_MISC, 2)

#define MSG_TYPE_CAN_FRAME     (_IO_MAX + 1)
#define MSG_TYPE_GET_TELEMETRY (_IO_MAX + 2)

typedef struct {
    uint32_t can_id;
    uint8_t  dlc;
    uint8_t  data[8];
    uint64_t ingress_ns;
} can_frame_t;

struct vcan_stats {
    uint64_t rx_frames;
    uint64_t tx_frames;
    uint64_t last_rx_ns;
    uint64_t dropped_frames;
    uint64_t rejected_frames;
};

typedef struct {
    uint16_t type;
    can_frame_t frame;
} aeb_msg_t;

typedef struct {
    uint8_t  aeb_engaged;
    uint8_t  brake_pressure_pct;
    uint16_t distance_cm;
    uint16_t speed_kmh;
    uint64_t last_latency_ns;
    uint64_t min_latency_ns;
    uint64_t max_latency_ns;
    uint64_t total_cycles;
    uint64_t hazard_trips;
    uint8_t watchdog_tripped;
    uint64_t watchdog_trips;
    uint64_t watchdog_age_ns;
} aeb_reply_t;

#endif
