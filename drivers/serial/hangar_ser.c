/*
 * HANGAR 8250/16550A Serial Console Resource Manager (/dev/ser1)
 *
 * Provides a guaranteed /dev/ser1 POSIX character device on COM1 (0x3f8)
 * for stripped-down microVMs (QEMU microvm & Firecracker) without ACPI/hwinfo.
 */

#include <errno.h>
#include <fcntl.h>
#include <hw/inout.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dcmd_chr.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <termios.h>
#include <unistd.h>

#define COM1_PORT 0x3f8

static struct termios g_termios = {
    .c_iflag = ICRNL | IXON,
    .c_oflag = OPOST | ONLCR,
    .c_cflag = CS8 | CREAD | CLOCAL,
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK,
};

static void com1_putc(char c) {
    if (c == '\n') {
        com1_putc('\r');
    }
    while ((in8(COM1_PORT + 5) & 0x20) == 0) {
        /* wait for THR empty */
    }
    out8(COM1_PORT, (uint8_t)c);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;

    size_t nbytes = msg->i.nbytes;
    char *buf = malloc(nbytes);
    if (!buf) return ENOMEM;

    resmgr_msgread(ctp, buf, nbytes, sizeof(msg->i));
    for (size_t i = 0; i < nbytes; i++) {
        com1_putc(buf[i]);
    }
    free(buf);
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;

    size_t nbytes = msg->i.nbytes;
    if (nbytes == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }

    char *buf = malloc(nbytes);
    if (!buf) return ENOMEM;

    size_t count = 0;
    while (count == 0) {
        if (in8(COM1_PORT + 5) & 0x01) {
            char c = (char)in8(COM1_PORT);
            if (c == '\r') c = '\n';
            buf[count++] = c;
            com1_putc(c);
            break;
        }
        usleep(5000);
    }

    MsgReply(ctp->rcvid, (int)count, buf, count);
    free(buf);
    return _RESMGR_NOREPLY;
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) return status;

    switch ((unsigned)msg->i.dcmd) {
    case DCMD_CHR_ISATTY:
        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.ret_val = 1;
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    case DCMD_CHR_TCGETATTR: {
        struct termios *tp = (struct termios *)_DEVCTL_DATA(msg->o);
        *tp = g_termios;
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(struct termios));
    }
    case DCMD_CHR_TCSETATTR:
    case DCMD_CHR_TCSETATTRD:
    case DCMD_CHR_TCSETATTRF: {
        struct termios *tp = (struct termios *)_DEVCTL_DATA(msg->i);
        g_termios = *tp;
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }
    default:
        return ENOSYS;
    }
}

int main(void) {
    ThreadCtl(_NTO_TCTL_IO, 0);

    dispatch_t *dpp = dispatch_create();
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.devctl = io_devctl;

    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;

    if (resmgr_attach(dpp, &rattr, "/dev/ser1", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) < 0) {
        perror("resmgr_attach /dev/ser1");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (1) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }
    return 0;
}
