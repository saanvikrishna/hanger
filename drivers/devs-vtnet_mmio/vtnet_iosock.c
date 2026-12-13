/*
 * HANGAR io-sock Native VirtIO-Net MMIO Driver (x86_64)
 *
 * Bridges QNX 8.0 io-sock (FreeBSD ifnet/mbuf stack) to VirtIO-Net MMIO
 * via vtnet_mmio_hw, using a FreeBSD kthread (curthread-safe) for
 * interrupt-driven RX delivery.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/module.h>
#include <sys/mbuf.h>
#include <sys/socket.h>
#include <sys/sockio.h>
#include <sys/sysctl.h>

#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_var.h>
#include <net/if_types.h>
#include <net/vnet.h>

#include <qnx/qnx_modload.h>

#include "vtnet_mmio_hw.h"

struct _iosock_module_version iosock_module_version = IOSOCK_MODULE_VER_SYM_INIT;

static int vtnet_drvr_ver = IOSOCK_VERSION_CUR;
SYSCTL_INT(_qnx_driver, OID_AUTO, vtnet_mmio, CTLFLAG_RD, &vtnet_drvr_ver, 0,
           "HANGAR VirtIO-Net MMIO driver version");

static if_t g_ifp = NULL;
static volatile int g_running = 0;
static volatile int g_rx_done = 1;
static uint8_t g_rx_scratch[2048]; /* used only by the single RX kthread */

static void vtnet_if_init(void *arg) {
    (void)arg;
    if (g_ifp != NULL) {
        if_setdrvflagbits(g_ifp, IFF_DRV_RUNNING, 0);
    }
}

static int vtnet_if_ioctl(if_t ifp, u_long cmd, caddr_t data) {
    if (cmd == SIOCSIFFLAGS) {
        if (if_getflags(ifp) & IFF_UP) {
            if_setdrvflagbits(ifp, IFF_DRV_RUNNING, 0);
        } else {
            if_setdrvflagbits(ifp, 0, IFF_DRV_RUNNING);
        }
        return 0;
    }
    return ether_ioctl(ifp, cmd, data);
}

static int vtnet_if_transmit(if_t ifp, struct mbuf *m) {
    if (m == NULL) {
        return 0;
    }
    int len = m->m_pkthdr.len;
    int slot = -1;
    /* Reserve a per-descriptor DMA buffer (takes the TX lock), copy the frame
     * straight into it, then submit. No shared scratch buffer, no busy-wait. */
    uint8_t *buf = (len > 0) ? vtnet_hw_tx_reserve((uint32_t)len, &slot) : NULL;
    if (buf == NULL) {
        if_inc_counter(ifp, IFCOUNTER_OERRORS, 1);
        m_freem(m);
        return ENOBUFS;
    }
    m_copydata(m, 0, len, (caddr_t)buf);
    vtnet_hw_tx_commit(slot, (uint32_t)len);
    if_inc_counter(ifp, IFCOUNTER_OPACKETS, 1);
    if_inc_counter(ifp, IFCOUNTER_OBYTES, len);
    m_freem(m);
    return 0;
}

static void vtnet_rx_kthread(void *arg) {
    (void)arg;
    while (g_running) {
        uint32_t pkt_len = 0;
        int rc = vtnet_hw_wait_rx(g_rx_scratch, sizeof(g_rx_scratch), &pkt_len);
        if (rc < 0) {
            break;
        }
        if (rc == 0 || pkt_len == 0 || g_ifp == NULL) {
            continue;
        }
        if (!(if_getdrvflags(g_ifp) & IFF_DRV_RUNNING)) {
            continue;
        }
        struct mbuf *m = m_devget((char *)g_rx_scratch, (int)pkt_len, 0, g_ifp, NULL);
        if (m == NULL) {
            if_inc_counter(g_ifp, IFCOUNTER_IQDROPS, 1);
        } else {
            if_inc_counter(g_ifp, IFCOUNTER_IPACKETS, 1);
            struct epoch_tracker et;
            CURVNET_SET(if_getvnet(g_ifp));
            NET_EPOCH_ENTER(et);
            if_input(g_ifp, m);
            NET_EPOCH_EXIT(et);
            CURVNET_RESTORE();
        }
    }
    g_rx_done = 1;
    kthread_exit();
}

static void vtnet_mmio_sysinit(void *arg) {
    (void)arg;
    uint8_t mac[6];
    if (vtnet_hw_init(mac) != 0) {
        return;
    }

    if_t ifp = if_alloc(IFT_ETHER);
    if (ifp == NULL) {
        vtnet_hw_shutdown();
        return;
    }

    if_initname(ifp, "vtnet", 0);
    if_setflags(ifp, IFF_BROADCAST | IFF_SIMPLEX | IFF_MULTICAST);
    if_setinitfn(ifp, vtnet_if_init);
    if_setioctlfn(ifp, vtnet_if_ioctl);
    if_settransmitfn(ifp, vtnet_if_transmit);
    if_setbaudrate(ifp, IF_Gbps(10));

    g_ifp = ifp;
    ether_ifattach(ifp, mac);
    if_setdrvflagbits(ifp, IFF_DRV_RUNNING, 0);
    if_link_state_change(ifp, LINK_STATE_UP);

    g_running = 1;
    g_rx_done = 0;
    if (kthread_add(vtnet_rx_kthread, NULL, NULL, NULL, 0, 0, "vtnet_rx") != 0) {
        g_rx_done = 1;
        g_running = 0;
        ether_ifdetach(ifp);
        if_free(ifp);
        g_ifp = NULL;
        vtnet_hw_shutdown();
    }
}

static void vtnet_mmio_sysuninit(void *arg) {
    (void)arg;
    /* Stop the RX kthread and wait for it to leave the hardware layer before
     * any MMIO or DMA memory is released. */
    g_running = 0;
    vtnet_hw_stop();
    for (int i = 0; i < 50 && !g_rx_done; i++) {
        pause("vtnstop", hz / 20);
    }
    vtnet_hw_shutdown();
    if (g_ifp != NULL) {
        ether_ifdetach(g_ifp);
        if_free(g_ifp);
        g_ifp = NULL;
    }
}

SYSINIT(vtnet_mmio_init, SI_SUB_DRIVERS, SI_ORDER_ANY, vtnet_mmio_sysinit, NULL);
SYSUNINIT(vtnet_mmio_uninit, SI_SUB_DRIVERS, SI_ORDER_ANY, vtnet_mmio_sysuninit, NULL);
