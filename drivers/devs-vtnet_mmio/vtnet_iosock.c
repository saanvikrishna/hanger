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
static uint8_t g_tx_scratch[2048];
static uint8_t g_rx_scratch[2048];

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
    if (len > 0 && len <= (int)sizeof(g_tx_scratch)) {
        m_copydata(m, 0, len, (caddr_t)g_tx_scratch);
        vtnet_hw_tx(g_tx_scratch, (uint32_t)len);
    }
    m_freem(m);
    (void)ifp;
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
        if (m != NULL) {
            struct epoch_tracker et;
            CURVNET_SET(if_getvnet(g_ifp));
            NET_EPOCH_ENTER(et);
            if_input(g_ifp, m);
            NET_EPOCH_EXIT(et);
            CURVNET_RESTORE();
        }
    }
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
    kthread_add(vtnet_rx_kthread, NULL, NULL, NULL, 0, 0, "vtnet_rx");
}

static void vtnet_mmio_sysuninit(void *arg) {
    (void)arg;
    g_running = 0;
    vtnet_hw_shutdown();
    if (g_ifp != NULL) {
        ether_ifdetach(g_ifp);
        if_free(g_ifp);
        g_ifp = NULL;
    }
}

SYSINIT(vtnet_mmio_init, SI_SUB_DRIVERS, SI_ORDER_ANY, vtnet_mmio_sysinit, NULL);
SYSUNINIT(vtnet_mmio_uninit, SI_SUB_DRIVERS, SI_ORDER_ANY, vtnet_mmio_sysuninit, NULL);
