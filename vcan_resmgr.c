#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <devctl.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "aegis_proto.h"

#define RING_SIZE 64

static can_frame_t ring[RING_SIZE];
static int head = 0, tail = 0, count = 0;
static struct vcan_stats stats = {0};

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          attr;

int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status;
    if ((status = iofunc_read_verify(ctp, msg, ocb, NULL)) != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    if (msg->i.nbytes < sizeof(can_frame_t)) return EINVAL;

    if (count == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    can_frame_t frame = ring[tail];
    tail = (tail + 1) % RING_SIZE;
    count--;
    stats.rx_frames++;
    stats.last_rx_ns = monotonic_ns();

    _IO_SET_READ_NBYTES(ctp, sizeof(frame));
    /* Reply before the stack-local frame goes out of scope. */
    MsgReply(ctp->rcvid, sizeof(frame), &frame, sizeof(frame));
    return _RESMGR_NOREPLY;
}

int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status;
    if ((status = iofunc_write_verify(ctp, msg, ocb, NULL)) != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    if (msg->i.nbytes != sizeof(can_frame_t)) return EINVAL;

    can_frame_t frame;
    if (resmgr_msgread(ctp, &frame, sizeof(frame), sizeof(msg->i)) != sizeof(frame)) return EINVAL;
    if (frame.dlc > 8 || frame.can_id > 0x7ff ||
        (frame.can_id == CAN_ID_RADAR_OBSTACLE && frame.dlc != 4) ||
        (frame.can_id == CAN_ID_BRAKE_ACTUATOR && frame.dlc != 1)) {
        stats.rejected_frames++;
        return EINVAL;
    }
    frame.ingress_ns = monotonic_ns();
    if (!frame.ingress_ns) return EIO;

    if (count == RING_SIZE) {
        tail = (tail + 1) % RING_SIZE;
        count--;
        stats.dropped_frames++;
    }
    ring[head] = frame;
    head = (head + 1) % RING_SIZE;
    count++;
    stats.tx_frames++;

    _IO_SET_WRITE_NBYTES(ctp, sizeof(frame));
    return _RESMGR_NPARTS(0);
}

int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status;
    if ((status = iofunc_devctl_default(ctp, msg, ocb)) != _RESMGR_DEFAULT) return status;

    switch (msg->i.dcmd) {
        case IOCTL_VCAN_GET_STATS: {
            if (msg->i.nbytes < sizeof(stats)) return EINVAL;
            struct vcan_stats *out = _DEVCTL_DATA(msg->o);
            *out = stats;
            memset(&msg->o, 0, sizeof(msg->o));
            msg->o.nbytes = sizeof(stats);
            return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(stats));
        }
        case IOCTL_VCAN_RESET_STATS:
            memset(&stats, 0, sizeof(stats));
            memset(&msg->o, 0, sizeof(msg->o));
            return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
        default:
            return ENOSYS;
    }
}

int main(void) {
    struct sched_param param = { .sched_priority = 45 };
    if (sched_setscheduler(0, SCHED_FIFO, &param) == -1) {
        perror("vcan FIFO 45"); return EXIT_FAILURE;
    }
    dispatch_t *dpp = dispatch_create();
    if (!dpp) { perror("dispatch_create"); return EXIT_FAILURE; }

    resmgr_attr_t resmgr_attr;
    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max = 1;
    resmgr_attr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read   = io_read;
    io_funcs.write  = io_write;
    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    int id = resmgr_attach(dpp, &resmgr_attr, VCAN_DEV_PATH, _FTYPE_ANY, 0,
                           &connect_funcs, &io_funcs, &attr);
    if (id == -1) { perror("resmgr_attach"); return EXIT_FAILURE; }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    printf("[vcan_resmgr] Registered QNX Character Driver at %s\n", VCAN_DEV_PATH);
    fflush(stdout);

    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            perror("dispatch_block");
            return EXIT_FAILURE;
        }
        dispatch_handler(ctp);
    }
    return EXIT_SUCCESS;
}
