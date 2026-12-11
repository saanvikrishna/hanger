#!/proc/boot/ksh
start_net() {
    /proc/boot/io-sock -d vtnet_mmio &
    /proc/boot/waitfor /dev/socket 3 >/dev/null 2>&1
    /proc/boot/ifconfig vtnet0 10.0.2.15/24 up >/dev/null 2>&1
}

start_net
while true; do
    /proc/boot/sleep 1
    if ! /proc/boot/ifconfig lo0 >/dev/null 2>&1; then
        echo "HANGAR_NET_SUPERVISOR: io-sock exited, restarting..."
        /proc/boot/sleep 1
        start_net
        echo "HANGAR_NET_SUPERVISOR: vtnet0 recovered"
    fi
done
