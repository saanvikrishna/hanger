#!/proc/boot/ksh
# HANGAR network supervisor (runs inside the QNX guest).
#
# Starts io-sock with the devs-vtnet_mmio.so virtio-net driver, configures
# vtnet0 (when the ECU has a virtio-net device), and restarts the network
# stack if io-sock dies or vtnet0 stops running. Restarts back off from 1 s
# up to 8 s.

IOSOCK_PID=""
HAVE_VTNET=0

wait_socket() {
    n=0
    while [ ! -e /dev/socket ] && [ $n -lt 50 ]; do
        /proc/boot/sleep 0.1
        n=$((n + 1))
    done
    [ -e /dev/socket ]
}

start_net() {
    on -T io_sock_t /proc/boot/io-sock -d vtnet_mmio &
    IOSOCK_PID=$!
    wait_socket || return 1
    /proc/boot/ifconfig vtnet0 10.0.2.15/24 up >/dev/null 2>&1
}

net_healthy() {
    kill -0 "$IOSOCK_PID" 2>/dev/null || return 1
    [ $HAVE_VTNET -eq 0 ] && return 0
    /proc/boot/ifconfig vtnet0 2>/dev/null | /proc/boot/grep -q RUNNING
}

start_net
/proc/boot/ifconfig vtnet0 >/dev/null 2>&1 && HAVE_VTNET=1
backoff=1
while true; do
    /proc/boot/sleep 1
    if ! net_healthy; then
        echo "HANGAR_NET_SUPERVISOR: io-sock exited, restarting..."
        kill -9 "$IOSOCK_PID" 2>/dev/null
        /proc/boot/sleep $backoff
        if start_net && net_healthy; then
            echo "HANGAR_NET_SUPERVISOR: vtnet0 recovered"
            backoff=1
        else
            echo "HANGAR_NET_SUPERVISOR: restart failed, retrying"
            [ $backoff -lt 8 ] && backoff=$((backoff * 2))
        fi
    fi
done
