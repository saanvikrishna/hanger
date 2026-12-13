/*
 * HANGAR 8250/16550A Serial Console Resource Manager (/dev/ser1)
 *
 * Provides /dev/ser1 on COM1 (0x3f8) for stripped-down microVMs (QEMU microvm
 * and Firecracker) that have no ACPI/hwinfo serial enumeration.
 *
 * Design:
 *   - An RX thread waits for the UART receive interrupt (IRQ 4, attached with
 *     InterruptAttachEvent) with a 10 ms timed fallback poll, drains the FIFO
 *     into a ring buffer, performs input processing (ICRNL, ECHO) and sends a
 *     pulse to the resource-manager channel.
 *   - read() never blocks the resource manager: if no input is available the
 *     client is queued (or gets EAGAIN with O_NONBLOCK) and is replied to when
 *     the RX pulse arrives. Writers are never delayed by a waiting reader.
 *   - ICANON reads complete on a newline; non-canonical reads return as soon
 *     as any input is available. Blocked readers are released with EINTR when
 *     the client is signalled (io_unblock).
 *   - Session support: /dev/ser1 can be a controlling terminal (tcsetsid(),
 *     tcsetpgrp() via procmgr_session()), and with ISIG set, Ctrl-C and Ctrl-\
 *     signal the foreground process group, so shells get full job control.
 */

#include <errno.h>
#include <fcntl.h>
#include <hw/inout.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/dcmd_chr.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <signal.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define COM1_PORT     0x3f8
#define COM1_IRQ      4
#define RX_RING_SIZE  4096u
#define MAX_WAITERS   16
#define PULSE_RX      (_PULSE_CODE_MINAVAIL + 3)

static struct termios g_termios = {
    .c_iflag = ICRNL,
    .c_oflag = OPOST | ONLCR,
    .c_cflag = CS8 | CREAD | CLOCAL,
    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK,
};

static pid_t g_sid = -1;    /* session that owns this terminal */
static pid_t g_pgrp = -1;   /* foreground process group */

static pthread_mutex_t g_tx_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_rx_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_ring[RX_RING_SIZE];
static unsigned g_head, g_tail;   /* producer: RX thread, consumer: resmgr */

struct waiter {
    rcvid_t rcvid;
    size_t nbytes;
    RESMGR_OCB_T *ocb;
};
static struct waiter g_waiters[MAX_WAITERS];
static int g_nwaiters;
static int g_self_coid = -1;

/* ---- output ---------------------------------------------------------- */

static void com1_putc_raw(char c) {
    while ((in8(COM1_PORT + 5) & 0x20) == 0) {
        /* THR empty */
    }
    out8(COM1_PORT, (uint8_t)c);
}

static void com1_write(const char *buf, size_t n) {
    pthread_mutex_lock(&g_tx_lock);
    for (size_t i = 0; i < n; i++) {
        if (buf[i] == '\n' && (g_termios.c_oflag & (OPOST | ONLCR)) == (OPOST | ONLCR)) {
            com1_putc_raw('\r');
        }
        com1_putc_raw(buf[i]);
    }
    pthread_mutex_unlock(&g_tx_lock);
}

/* ---- input ----------------------------------------------------------- */

static unsigned ring_count(void) { return g_head - g_tail; }

static void *rx_thread(void *arg) {
    (void)arg;
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        perror("hangar-ser: rx ThreadCtl(_NTO_TCTL_IO)");
        return NULL;
    }
    struct sigevent ev;
    SIGEV_INTR_INIT(&ev);
    int iid = InterruptAttachEvent(COM1_IRQ, &ev, _NTO_INTR_FLAGS_TRK_MSK);
    if (iid != -1) {
        out8(COM1_PORT + 1, 0x01); /* IER: received-data-available interrupt */
    }

    for (;;) {
        if (iid != -1) {
            uint64_t timeout = 10000000ULL; /* 10 ms fallback poll */
            TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_INTR, NULL, &timeout, NULL);
            InterruptWait(0, NULL);
        } else {
            struct timespec ts = {0, 5000000};
            nanosleep(&ts, NULL);
        }

        int got = 0;
        char echo[64];
        size_t necho = 0;
        pthread_mutex_lock(&g_rx_lock);
        while (in8(COM1_PORT + 5) & 0x01) {
            char c = (char)in8(COM1_PORT);
            if (c == '\r' && (g_termios.c_iflag & ICRNL)) {
                c = '\n';
            }
            if ((g_termios.c_lflag & ISIG) && g_pgrp > 0 &&
                (c == g_termios.c_cc[VINTR] || c == g_termios.c_cc[VQUIT])) {
                int sig = (c == g_termios.c_cc[VINTR]) ? SIGINT : SIGQUIT;
                procmgr_session(0, g_pgrp, sig, PROCMGR_SESSION_SIGNAL_PGRP);
                g_tail = g_head;            /* flush pending input, like a tty */
                continue;
            }
            if (ring_count() < RX_RING_SIZE) {
                g_ring[g_head++ % RX_RING_SIZE] = c;
                got = 1;
            }
            if ((g_termios.c_lflag & ECHO) && necho < sizeof(echo)) {
                echo[necho++] = c;
            }
        }
        pthread_mutex_unlock(&g_rx_lock);

        if (necho) {
            com1_write(echo, necho);
        }
        if (got) {
            MsgSendPulse(g_self_coid, -1, PULSE_RX, 0);
        }
        if (iid != -1) {
            InterruptUnmask(COM1_IRQ, iid);
        }
    }
    return NULL;
}

/* Copy up to n bytes for a reader; returns 0 if the read must keep waiting. */
static size_t take_input(char *out, size_t n) {
    pthread_mutex_lock(&g_rx_lock);
    unsigned avail = ring_count();
    size_t len = 0;
    if (avail > 0) {
        if (g_termios.c_lflag & ICANON) {
            /* Canonical: a read completes at the end of a line (or when the
             * caller's buffer is full). */
            int have_line = 0;
            for (unsigned i = 0; i < avail; i++) {
                if (g_ring[(g_tail + i) % RX_RING_SIZE] == '\n' || i + 1 >= n) {
                    have_line = 1;
                    len = i + 1;
                    break;
                }
            }
            if (!have_line) {
                len = 0;
            }
        } else {
            len = avail;
        }
        if (len > n) {
            len = n;
        }
        for (size_t i = 0; i < len; i++) {
            out[i] = g_ring[g_tail++ % RX_RING_SIZE];
        }
    }
    pthread_mutex_unlock(&g_rx_lock);
    return len;
}

static void service_waiters(void) {
    char buf[RX_RING_SIZE];
    int i = 0;
    while (i < g_nwaiters) {
        size_t n = take_input(buf, g_waiters[i].nbytes);
        if (n == 0) {
            break; /* FIFO order: later readers wait behind the first */
        }
        MsgReply(g_waiters[i].rcvid, (long)n, buf, n);
        memmove(&g_waiters[i], &g_waiters[i + 1], (size_t)(g_nwaiters - i - 1) * sizeof(g_waiters[0]));
        g_nwaiters--;
    }
}

static int rx_pulse(message_context_t *ctp, int code, unsigned flags, void *handle) {
    (void)ctp; (void)code; (void)flags; (void)handle;
    service_waiters();
    return 0;
}

/* ---- resource manager ------------------------------------------------ */

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t total = msg->i.nbytes;
    size_t done = 0;
    char buf[512];
    while (done < total) {
        size_t chunk = total - done;
        if (chunk > sizeof(buf)) chunk = sizeof(buf);
        ssize_t got = resmgr_msgread(ctp, buf, chunk, sizeof(msg->i) + done);
        if (got <= 0) break;
        com1_write(buf, (size_t)got);
        done += (size_t)got;
    }
    _IO_SET_WRITE_NBYTES(ctp, done);
    return EOK;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb) {
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    size_t nbytes = msg->i.nbytes;
    if (nbytes == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    if (nbytes > RX_RING_SIZE) nbytes = RX_RING_SIZE;

    if (g_nwaiters == 0) {
        char buf[RX_RING_SIZE];
        size_t n = take_input(buf, nbytes);
        if (n > 0) {
            MsgReply(ctp->rcvid, (long)n, buf, n);
            return _RESMGR_NOREPLY;
        }
    }
    if (ocb->ioflag & O_NONBLOCK) {
        return EAGAIN;
    }
    if (g_nwaiters >= MAX_WAITERS) {
        return EBUSY;
    }
    g_waiters[g_nwaiters].rcvid = ctp->rcvid;
    g_waiters[g_nwaiters].nbytes = nbytes;
    g_waiters[g_nwaiters].ocb = ocb;
    g_nwaiters++;
    return _RESMGR_NOREPLY;
}

static void drop_waiter(int idx, int err) {
    MsgError(g_waiters[idx].rcvid, err);
    memmove(&g_waiters[idx], &g_waiters[idx + 1], (size_t)(g_nwaiters - idx - 1) * sizeof(g_waiters[0]));
    g_nwaiters--;
}

static int io_unblock(resmgr_context_t *ctp, io_pulse_t *msg, RESMGR_OCB_T *ocb) {
    (void)msg; (void)ocb;
    for (int i = 0; i < g_nwaiters; i++) {
        if (g_waiters[i].rcvid == ctp->rcvid) {
            drop_waiter(i, EINTR);
            break;
        }
    }
    return _RESMGR_NOREPLY;
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, RESMGR_OCB_T *ocb) {
    for (int i = 0; i < g_nwaiters;) {
        if (g_waiters[i].ocb == ocb) {
            drop_waiter(i, EBADF);
        } else {
            i++;
        }
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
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
        pthread_mutex_lock(&g_rx_lock);
        *tp = g_termios;
        pthread_mutex_unlock(&g_rx_lock);
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(struct termios));
    }
    case DCMD_CHR_TCSETATTR:
    case DCMD_CHR_TCSETATTRD:
    case DCMD_CHR_TCSETATTRF: {
        if ((size_t)msg->i.nbytes < sizeof(struct termios)) {
            return EINVAL;
        }
        struct termios *tp = (struct termios *)_DEVCTL_DATA(msg->i);
        pthread_mutex_lock(&g_rx_lock);
        g_termios = *tp;
        if ((unsigned)msg->i.dcmd == (unsigned)DCMD_CHR_TCSETATTRF) {
            g_tail = g_head; /* discard pending input */
        }
        pthread_mutex_unlock(&g_rx_lock);
        memset(&msg->o, 0, sizeof(msg->o));
        /* A mode change (e.g. leaving canonical mode) may satisfy a waiter. */
        service_waiters();
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }
    case DCMD_CHR_TCSETSID: {
        /* tcsetsid(): this terminal becomes the session's controlling tty */
        if ((size_t)msg->i.nbytes < sizeof(pid_t)) return EINVAL;
        g_sid = *(pid_t *)_DEVCTL_DATA(msg->i);
        g_pgrp = g_sid;
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }
    case DCMD_CHR_TCGETSID:
    case DCMD_CHR_TCGETPGRP: {
        pid_t *out = (pid_t *)_DEVCTL_DATA(msg->o);
        pid_t v = ((unsigned)msg->i.dcmd == (unsigned)DCMD_CHR_TCGETSID) ? g_sid : g_pgrp;
        if (v <= 0) return ENOTTY;
        *out = v;
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(pid_t));
    }
    case DCMD_CHR_TCSETPGRP: {
        /* tcsetpgrp(): move the foreground process group (job control) */
        if ((size_t)msg->i.nbytes < sizeof(pid_t)) return EINVAL;
        pid_t pgrp = *(pid_t *)_DEVCTL_DATA(msg->i);
        if (g_sid <= 0) return ENOTTY;
        if (procmgr_session(0, g_sid, pgrp, PROCMGR_SESSION_SETPGRP) == -1) return errno;
        g_pgrp = pgrp;
        memset(&msg->o, 0, sizeof(msg->o));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o));
    }
    default:
        return ENOTTY;
    }
}

int main(void) {
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        perror("hangar-ser: ThreadCtl(_NTO_TCTL_IO)");
        return 1;
    }
    /* 115200 8N1, FIFO enabled, OUT2 set so the UART IRQ reaches the IOAPIC. */
    out8(COM1_PORT + 1, 0x00);
    out8(COM1_PORT + 3, 0x80);
    out8(COM1_PORT + 0, 0x01);
    out8(COM1_PORT + 1, 0x00);
    out8(COM1_PORT + 3, 0x03);
    out8(COM1_PORT + 2, 0xC7);
    out8(COM1_PORT + 4, 0x0B);

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("hangar-ser: dispatch_create");
        return 1;
    }
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.write = io_write;
    io_funcs.devctl = io_devctl;
    io_funcs.unblock = io_unblock;
    io_funcs.close_ocb = io_close_ocb;

    iofunc_attr_init(&attr, S_IFCHR | 0620, NULL, NULL);

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 4096;

    if (resmgr_attach(dpp, &rattr, "/dev/ser1", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) < 0) {
        perror("resmgr_attach /dev/ser1");
        return 1;
    }
    if (pulse_attach(dpp, 0, PULSE_RX, rx_pulse, NULL) == -1) {
        perror("hangar-ser: pulse_attach");
        return 1;
    }
    g_self_coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    if (g_self_coid == -1) {
        perror("hangar-ser: message_connect");
        return 1;
    }

    pthread_t tid;
    if (pthread_create(&tid, NULL, rx_thread, NULL) != 0) {
        perror("hangar-ser: pthread_create");
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    while (ctp != NULL) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            break;
        }
        dispatch_handler(ctp);
    }
    return 0;
}
