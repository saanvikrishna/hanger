#!/usr/bin/env python3
"""
HANGAR fleet orchestrator: virtual QNX 8.0 ECUs on Firecracker and QEMU microvm.

Launches N QNX 8.0 microVMs (Firecracker or QEMU -M microvm) with per-ECU
sparse disk overlays, collects readiness & test results (JUnit XML), and
supports Firecracker VM snapshot/restore cloning.
"""

import argparse
import concurrent.futures
import http.client
import json
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time
import xml.etree.ElementTree as ET
from pathlib import Path

STATE_DIR = Path(".hangar")
LOGS_DIR = STATE_DIR / "logs"
CONFIGS_DIR = STATE_DIR / "configs"
DISKS_DIR = Path("/tmp/hangar-disks")
FLEET_FILE = STATE_DIR / "fleet.json"


class UnixHTTPConnection(http.client.HTTPConnection):
    def __init__(self, socket_path: str):
        super().__init__("localhost")
        self.socket_path = socket_path

    def connect(self) -> None:
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.connect(self.socket_path)


def fc_api(sock_path: str, method: str, path: str, body: dict | None = None) -> tuple[int, str]:
    conn = UnixHTTPConnection(sock_path)
    headers = {"Accept": "application/json", "Content-Type": "application/json"}
    payload = json.dumps(body) if body is not None else None
    conn.request(method, path, body=payload, headers=headers)
    resp = conn.getresponse()
    data = resp.read().decode("utf-8", errors="replace")
    conn.close()
    return resp.status, data


def find_firecracker() -> str:
    local_fc = Path.home() / ".local" / "bin" / "firecracker"
    if local_fc.exists():
        return str(local_fc)
    return "firecracker"


def is_pid_alive(pid: int) -> bool:
    try:
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def guest_line(txt: str, pattern: str) -> re.Match | None:
    """Match a guest marker as a whole console line (not a substring).

    The serial console echoes typed input, so a bare substring search could be
    satisfied by the echo of a command rather than by real guest output.
    """
    return re.search(rf"^{pattern}\r?$", txt, re.MULTILINE)


def create_sparse_disk(path: Path, size_mb: int) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.truncate(size_mb * 1024 * 1024)


def launch_instance(idx: int, backend: str, kernel: str, mem_mb: int,
                    disk_mb: int, timeout_s: float, net: bool = False) -> dict:
    ecu_id = f"ecu-{idx:03d}"
    log_path = LOGS_DIR / f"{ecu_id}.log"
    disk_path = DISKS_DIR / f"{ecu_id}.img"
    if disk_mb > 0:
        create_sparse_disk(disk_path, disk_mb)

    net_port = 0
    exec_port = 0
    if backend == "firecracker":
        cfg_path = CONFIGS_DIR / f"{ecu_id}.json"
        drives = []
        if disk_mb > 0:
            drives.append({
                "drive_id": "vda",
                "path_on_host": str(disk_path.resolve()),
                "is_root_device": False,
                "is_read_only": False,
            })
        cfg = {
            "boot-source": {
                "kernel_image_path": str(Path(kernel).resolve()),
                "boot_args": f"console=ttyS0 hangar.id={ecu_id}",
            },
            "machine-config": {
                "vcpu_count": 1,
                "mem_size_mib": mem_mb,
            },
            "drives": drives,
        }
        if net:
            tap_name = f"hgrtap{idx}" if Path(f"/sys/class/net/hgrtap{idx}").exists() else "hgrtap0"
            cfg["network-interfaces"] = [{
                "iface_id": "eth0",
                "guest_mac": f"AA:FC:00:00:{(idx >> 8) & 0xff:02X}:{idx & 0xff:02X}",
                "host_dev_name": tap_name,
            }]
        cfg_path.write_text(json.dumps(cfg, indent=2))
        cmd = [
            find_firecracker(),
            "--no-api",
            "--id", ecu_id,
            "--config-file", str(cfg_path),
        ]
    elif backend == "qemu":
        qboot = "/usr/share/qemu/qboot.rom"
        bios_args = ["-bios", qboot] if Path(qboot).exists() else []
        drive_args = []
        if disk_mb > 0:
            drive_args = [
                "-drive", f"id=hd0,file={disk_path},format=raw,if=none",
                "-device", "virtio-blk-device,drive=hd0",
            ]
        net_args = []
        if net:
            net_port = 18100 + idx
            net_args = [
                "-netdev", f"user,id=net0,hostfwd=tcp:127.0.0.1:{net_port}-:8080",
                "-device", "virtio-net-device,netdev=net0",
            ]
        cmd = [
            "qemu-system-x86_64",
            "-M", "microvm,x-option-roms=off,isa-serial=on,rtc=on",
            *bios_args,
            "-accel", "kvm",
            "-cpu", "host",
            "-m", f"{mem_mb}M",
            "-kernel", str(Path(kernel).resolve()),
            "-append", f"hangar.id={ecu_id}",
            *drive_args,
            *net_args,
            "-nographic",
            "-serial", "stdio",
            "-monitor", "none",
            "-no-reboot",
        ]
    else:
        raise ValueError(f"Unknown backend: {backend}")

    log_fh = open(log_path, "w", buffering=1)
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.DEVNULL,
        stdout=log_fh,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    log_fh.close()

    ready = False
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if log_path.exists():
            try:
                content = log_path.read_text(errors="replace")
                if guest_line(content, rf"HANGAR_READY id={re.escape(ecu_id)} .*"):
                    ready = True
                    break
            except OSError:
                pass
        if proc.poll() is not None:
            break
        time.sleep(0.05)

    return {
        "id": ecu_id,
        "pid": proc.pid,
        "backend": backend,
        "mem_mb": mem_mb,
        "disk": str(disk_path) if disk_mb > 0 else "",
        "net": net,
        "net_port": net_port,
        "exec_port": exec_port,
        "ready": ready,
        "log": str(log_path),
    }


def cmd_up(args: argparse.Namespace) -> int:
    kernel = args.kernel
    if not Path(kernel).exists():
        print(f"Error: kernel/image not found: {kernel}", file=sys.stderr)
        return 1

    STATE_DIR.mkdir(parents=True, exist_ok=True)
    LOGS_DIR.mkdir(parents=True, exist_ok=True)
    CONFIGS_DIR.mkdir(parents=True, exist_ok=True)

    if FLEET_FILE.exists():
        cmd_down(args)

    n = args.count
    staged_kernel = Path("/tmp/hangar-kernel.elf")
    if Path(kernel).resolve() != staged_kernel.resolve():
        shutil.copy2(kernel, staged_kernel)
    kernel_to_boot = str(staged_kernel)
    print(f"Launching {n} microVMs ({args.backend}, {args.mem} MiB RAM, {args.disk_mb} MiB disk) from {kernel}...")

    workers = min(n, args.parallel)
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        futs = [
            pool.submit(launch_instance, i, args.backend, kernel_to_boot, args.mem, args.disk_mb, args.timeout, args.net)
            for i in range(n)
        ]
        for fut in concurrent.futures.as_completed(futs):
            res = fut.result()
            results.append(res)
            print(f"  {res['id']}  {'ready' if res['ready'] else 'NOT READY'}  ({len(results)} of {n})", flush=True)

    results.sort(key=lambda r: r["id"])
    FLEET_FILE.write_text(json.dumps(results, indent=2))

    ready_count = sum(1 for r in results if r["ready"])
    alive_count = sum(1 for r in results if is_pid_alive(r["pid"]))
    print(f"{ready_count} of {n} microVMs reached ready ({alive_count} of {n} running)")
    return 0 if ready_count == n else 1


def cmd_status(_args: argparse.Namespace) -> int:
    if not FLEET_FILE.exists():
        print("No active fleet (.hangar/fleet.json not found).")
        return 0
    fleet = json.loads(FLEET_FILE.read_text())
    alive = 0
    ready = 0
    for inst in fleet:
        up = is_pid_alive(inst["pid"])
        if up:
            alive += 1
        if inst.get("ready"):
            ready += 1
        state = "RUNNING" if up else "STOPPED"
        rdy = "READY" if inst.get("ready") else "NOT_READY"
        net_info = f"tcp=:{inst['net_port']}" if inst.get("net_port") else ("net=tap" if inst.get("net") else "net=off")
        print(f"{inst['id']:8s}  pid={inst['pid']:<7d}  {inst['backend']:11s}  {state:7s}  {rdy:9s}  {net_info}")
    print(f"Summary: {alive}/{len(fleet)} running, {ready}/{len(fleet)} ready")
    return 0


def cmd_doctor(_args: argparse.Namespace) -> int:
    fc_path = Path(find_firecracker())
    qemu_path = shutil.which("qemu-system-x86_64")
    kvm_ok = os.access("/dev/kvm", os.R_OK | os.W_OK)
    pvh_elf = Path("build/hangar-qnx-pvh.elf").exists()
    ifs_bin = Path("build/hangar-microvm.ifs").exists()
    tap_ok = Path("/sys/class/net/hgrtap0").exists()

    checks = [
        ("/dev/kvm R/W", kvm_ok, "required for KVM acceleration (sudo usermod -aG kvm $USER)"),
        ("Firecracker", fc_path.exists() or shutil.which(str(fc_path)) is not None, str(fc_path)),
        ("QEMU x86_64", qemu_path is not None, qemu_path or "install qemu-system-x86"),
        ("PVH ELF64", pvh_elf, "build/hangar-qnx-pvh.elf (make -C bsp/pvh_shim qnx-pvh)"),
        ("QNX IFS", ifs_bin, "build/hangar-microvm.ifs (QNX_SDP=~/qnx800 bash scripts/build-qnx.sh)"),
        ("TAP hgrtap0 (opt)", tap_ok, "optional; rootless QEMU --net works without sudo"),
    ]
    for name, ok, detail in checks:
        tag = "OK  " if ok else "WARN"
        print(f"[{tag}] {name:18s} : {detail}")
    core_ok = kvm_ok and (qemu_path is not None) and pvh_elf
    return 0 if core_ok else 1


def cmd_verify(args: argparse.Namespace) -> int:
    if not FLEET_FILE.exists():
        print("No active fleet.", file=sys.stderr)
        return 1
    fleet = json.loads(FLEET_FILE.read_text())
    n = len(fleet)
    # Per-feature tallies: [passed, attached]. A feature that was not attached
    # to an ECU is reported as not applicable, never counted as a pass.
    tally = {"boot": [0, 0], "blk": [0, 0], "mount": [0, 0], "net": [0, 0]}
    passed = 0

    suite = ET.Element("testsuite", name="hangar-fleet", tests=str(n))
    failures = 0

    for inst in fleet:
        ecu = inst["id"]
        log_p = Path(inst["log"])
        alive = is_pid_alive(inst["pid"])
        txt = log_p.read_text(errors="replace") if log_p.exists() else ""
        want_disk = bool(inst.get("disk"))
        want_net = bool(inst.get("net"))

        results: dict[str, bool | None] = {}
        results["boot"] = alive and bool(guest_line(txt, rf"HANGAR_READY id={re.escape(ecu)} .*"))
        results["blk"] = bool(guest_line(txt, r"HANGAR_BLK_TEST PASS .*")) if want_disk else None
        results["mount"] = bool(guest_line(txt, r"HANGAR_MOUNT_TEST PASS .*")) if want_disk else None
        if not want_net:
            results["net"] = None
        elif inst.get("net_port"):
            # Host -> guest TCP through the guest's virtio-net driver; the reply
            # must carry this ECU's own identity.
            ok_net = False
            try:
                with socket.create_connection(("127.0.0.1", int(inst["net_port"])), timeout=2.0) as s:
                    reply = s.recv(128).decode("utf-8", errors="replace")
                    ok_net = reply.strip() == f"HANGAR_TCP_OK id={ecu}"
            except OSError:
                ok_net = False
            results["net"] = ok_net
        else:
            results["net"] = bool(guest_line(txt, r"HANGAR_NET_TEST PASS .*")) and bool(
                guest_line(txt, rf"HANGAR_READY id={re.escape(ecu)} .* net=1"))

        for key, val in results.items():
            if val is not None:
                tally[key][1] += 1
                tally[key][0] += int(val)

        ok = all(v for v in results.values() if v is not None)
        tc = ET.SubElement(suite, "testcase", classname=f"hangar.{inst['backend']}", name=ecu)
        props = ET.SubElement(tc, "properties")
        for key, val in results.items():
            ET.SubElement(props, "property", name=key,
                          value="n/a" if val is None else ("pass" if val else "fail"))
        if ok:
            passed += 1
        else:
            failures += 1
            fail_el = ET.SubElement(tc, "failure", message="ECU verification failed")
            fail_el.text = " ".join(
                f"{k}={'n/a' if v is None else ('pass' if v else 'fail')}" for k, v in results.items())

    suite.set("failures", str(failures))
    junit_path = getattr(args, "junit", None)
    if junit_path:
        Path(junit_path).parent.mkdir(parents=True, exist_ok=True)
        ET.ElementTree(suite).write(junit_path, encoding="utf-8", xml_declaration=True)
        print(f"JUnit XML written to {junit_path}")

    def fmt(key: str, label: str) -> str:
        ok_c, att = tally[key]
        return f"{ok_c} of {att} {label}" if att else f"{label} n/a (not attached)"

    print(", ".join([fmt("boot", "booted"), fmt("blk", "blk-ok"), fmt("mount", "mounted"),
                     fmt("net", "net-ok"), f"{passed} of {n} passed"]))
    return 0 if passed == n else 1


def cmd_snapshot(args: argparse.Namespace) -> int:
    snap_dir = Path(args.out).resolve()
    snap_dir.mkdir(parents=True, exist_ok=True)
    sock_path = str((snap_dir / "fc-snap.sock").resolve())
    Path(sock_path).unlink(missing_ok=True)

    disk_path = snap_dir / "vda.img"
    create_sparse_disk(disk_path, 16)
    log_path = snap_dir / "fc-snap.log"

    log_fh = open(log_path, "w", buffering=1)
    proc = subprocess.Popen(
        [find_firecracker(), "--api-sock", sock_path],
        stdin=subprocess.DEVNULL,
        stdout=log_fh,
        stderr=subprocess.STDOUT,
    )
    try:
        for _ in range(50):
            if Path(sock_path).exists():
                break
            time.sleep(0.05)

        staged_k = Path("/tmp/hangar-kernel-snap.elf")
        if Path(args.kernel).resolve() != staged_k.resolve():
            shutil.copy2(args.kernel, staged_k)
        fc_api(sock_path, "PUT", "/machine-config", {"vcpu_count": 1, "mem_size_mib": args.mem})
        fc_api(sock_path, "PUT", "/boot-source", {
            "kernel_image_path": str(staged_k),
            "boot_args": "console=ttyS0 hangar.id=ecu-snap",
        })
        fc_api(sock_path, "PUT", "/drives/vda", {
            "drive_id": "vda",
            "path_on_host": str(disk_path),
            "is_root_device": False,
            "is_read_only": False,
        })
        st, body = fc_api(sock_path, "PUT", "/actions", {"action_type": "InstanceStart"})
        if st >= 300:
            raise RuntimeError(f"InstanceStart failed ({st}): {body}")

        deadline = time.monotonic() + 15.0
        snap_ready = False
        while time.monotonic() < deadline:
            txt = log_path.read_text(errors="replace")
            if guest_line(txt, r"HANGAR_READY id=ecu-snap .*"):
                snap_ready = bool(guest_line(txt, r"HANGAR_MOUNT_TEST PASS .*"))
                time.sleep(0.5)
                break
            time.sleep(0.05)
        if not snap_ready:
            raise RuntimeError(f"template ECU did not reach ready with a mounted QNX6 disk; see {log_path}")

        fc_api(sock_path, "PATCH", "/vm", {"state": "Paused"})
        st, body = fc_api(sock_path, "PUT", "/snapshot/create", {
            "snapshot_type": "Full",
            "snapshot_path": str(snap_dir / "vmstate.snap"),
            "mem_file_path": str(snap_dir / "mem.snap"),
        })
        if st >= 300:
            raise RuntimeError(f"snapshot/create failed ({st}): {body}")
        print(f"Snapshot created in {snap_dir} (vmstate.snap + mem.snap)")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proc.kill()
        log_fh.close()
    return 0


def restore_one(idx: int, snap_dir: Path) -> dict:
    ecu_id = f"clone-{idx:03d}"
    sock_dir = Path("/tmp/hangar-socks")
    sock_dir.mkdir(parents=True, exist_ok=True)
    sock_path = str(sock_dir / f"{ecu_id}.sock")
    Path(sock_path).unlink(missing_ok=True)
    log_path = LOGS_DIR / f"{ecu_id}.log"

    clone_disk = DISKS_DIR / f"{ecu_id}.img"
    clone_disk.parent.mkdir(parents=True, exist_ok=True)
    snap_disk = snap_dir / "vda.img"
    if snap_disk.exists():
        shutil.copy2(snap_disk, clone_disk)

    log_fh = open(log_path, "w", buffering=1)
    proc = subprocess.Popen(
        [find_firecracker(), "--api-sock", sock_path],
        stdin=subprocess.PIPE,
        stdout=log_fh,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    log_fh.close()

    st, body = 500, ""
    running_state = False
    guest_verified = False
    for _ in range(100):
        try:
            st, body = fc_api(sock_path, "PUT", "/snapshot/load", {
                "snapshot_path": str(snap_dir / "vmstate.snap"),
                "mem_backend": {
                    "backend_path": str(snap_dir / "mem.snap"),
                    "backend_type": "File",
                },
                "resume_vm": False,
            })
            if st < 300 and snap_disk.exists():
                st, body = fc_api(sock_path, "PATCH", "/drives/vda", {
                    "drive_id": "vda",
                    "path_on_host": str(clone_disk.resolve()),
                })
            if st < 300:
                st, body = fc_api(sock_path, "PATCH", "/vm", {"state": "Resumed"})
            if st < 300:
                g_st, g_body = fc_api(sock_path, "GET", "/")
                if g_st < 300:
                    running_state = (json.loads(g_body).get("state") == "Running")
            break
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.05)

    # Each clone gets its own identity after restore: it writes a unique token
    # to its own QNX6 filesystem, reads it back, and unmounts (flushing it to
    # its own disk image). The empty quotes keep the console echo of the typed
    # command from ever matching the expected output lines.
    token = f"{ecu_id}-{os.urandom(4).hex()}"
    if running_state and proc.stdin is not None:
        script = (
            f'echo HANGAR_CLONE_""TOKEN={token} > /mnt/clone_id.txt\n'
            "cat /mnt/ecu_state.txt /mnt/clone_id.txt\n"
            "umount /mnt\n"
            f'echo HANGAR_CLONE_""DONE id={ecu_id}\n'
        )
        try:
            proc.stdin.write(script.encode())
            proc.stdin.flush()
        except OSError:
            pass
        g_deadline = time.monotonic() + 15.0
        while time.monotonic() < g_deadline:
            try:
                txt = log_path.read_text(errors="replace") if log_path.exists() else ""
            except OSError:
                txt = ""
            if guest_line(txt, rf"HANGAR_CLONE_DONE id={re.escape(ecu_id)}"):
                guest_verified = bool(
                    guest_line(txt, r"HANGAR_QNX6_MOUNT_OK id=ecu-snap")
                    and guest_line(txt, rf"HANGAR_CLONE_TOKEN={re.escape(token)}"))
                break
            time.sleep(0.05)

    ok = (st < 300) and running_state and guest_verified and is_pid_alive(proc.pid)
    return {
        "id": ecu_id,
        "pid": proc.pid,
        "backend": "firecracker-snap",
        "disk": str(clone_disk) if snap_disk.exists() else "",
        "token": token,
        "ready": ok,
        "log": str(log_path),
        "err": body if not ok else "",
        "_stdin": proc.stdin,
    }


def check_clone_isolation(results: list[dict]) -> int:
    """Host-side proof that every clone wrote only to its own disk image.

    Each clone's image must contain its own token and none of the others'.
    Returns the number of isolated clones.
    """
    tokens = {r["id"]: r["token"].encode() for r in results if r.get("disk")}
    isolated = 0
    for r in results:
        if not r.get("disk") or not r["ready"]:
            continue
        data = Path(r["disk"]).read_bytes()
        own = (b"HANGAR_CLONE_TOKEN=" + tokens[r["id"]]) in data
        foreign = sum(1 for cid, tok in tokens.items() if cid != r["id"] and tok in data)
        if own and foreign == 0:
            isolated += 1
        else:
            r["ready"] = False
            r["err"] = f"isolation check failed (own_token={own}, foreign_tokens={foreign})"
    return isolated


def cmd_restore(args: argparse.Namespace) -> int:
    snap_dir = Path(args.snap).resolve()
    if not (snap_dir / "vmstate.snap").exists():
        print(f"Error: snapshot not found in {snap_dir}", file=sys.stderr)
        return 1

    STATE_DIR.mkdir(parents=True, exist_ok=True)
    LOGS_DIR.mkdir(parents=True, exist_ok=True)
    if FLEET_FILE.exists():
        cmd_down(args)

    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(args.count, 16)) as pool:
        futs = [pool.submit(restore_one, i, snap_dir) for i in range(args.count)]
        for fut in concurrent.futures.as_completed(futs):
            res = fut.result()
            results.append(res)
            state = "running, token verified" if res["ready"] else "NOT READY"
            print(f"  {res['id']}  {state}  ({len(results)} of {args.count})", flush=True)

    results.sort(key=lambda r: r["id"])
    n = args.count
    alive_count = sum(1 for r in results if r["ready"])
    isolated = check_clone_isolation(results)
    for r in results:
        stdin = r.pop("_stdin", None)
        if stdin is not None:
            try:
                stdin.close()
            except OSError:
                pass
    FLEET_FILE.write_text(json.dumps(results, indent=2))
    ok_count = sum(1 for r in results if r["ready"])
    print(f"{alive_count} of {n} QNX microVM clones restored and wrote+read back a unique token; "
          f"{isolated} of {n} disk images isolated (own token only); {ok_count} of {n} passed")
    for r in results:
        if not r["ready"]:
            print(f"  {r['id']}: {r['err'][:200]}", file=sys.stderr)
    return 0 if ok_count == n else 1


def cmd_shell(args: argparse.Namespace) -> int:
    """Boot one QNX ECU on QEMU microvm with its console attached to this terminal.

    Type QNX commands at the ksh prompt; press Ctrl-A then X to power the ECU off.
    """
    kernel = Path(args.kernel)
    if not kernel.exists():
        print(f"Error: kernel/image not found: {kernel}", file=sys.stderr)
        return 1
    DISKS_DIR.mkdir(parents=True, exist_ok=True)
    disk = DISKS_DIR / f"{args.id}.img"
    if not disk.exists():
        create_sparse_disk(disk, args.disk_mb)
    qboot = "/usr/share/qemu/qboot.rom"
    cmd = [
        "qemu-system-x86_64", "-M", "microvm,x-option-roms=off,isa-serial=on,rtc=on",
        *(["-bios", qboot] if Path(qboot).exists() else []),
        "-accel", "kvm", "-cpu", "host", "-m", f"{args.mem}M",
        "-kernel", str(kernel.resolve()), "-append", f"hangar.id={args.id}",
        "-drive", f"id=hd0,file={disk},format=raw,if=none", "-device", "virtio-blk-device,drive=hd0",
        "-netdev", "user,id=net0", "-device", "virtio-net-device,netdev=net0",
        "-nographic", "-serial", "mon:stdio", "-monitor", "none", "-no-reboot",
    ]
    print(f"Booting QNX ECU '{args.id}' (Ctrl-A then X powers it off)...", flush=True)
    return subprocess.call(cmd)


def cmd_down(_args: argparse.Namespace) -> int:
    if not FLEET_FILE.exists():
        print("No active fleet.")
        return 0
    fleet = json.loads(FLEET_FILE.read_text())
    stopped = 0
    for inst in fleet:
        pid = inst["pid"]
        if is_pid_alive(pid):
            try:
                os.kill(pid, signal.SIGTERM)
                stopped += 1
            except OSError:
                pass
    time.sleep(0.2)
    for inst in fleet:
        pid = inst["pid"]
        if is_pid_alive(pid):
            try:
                os.kill(pid, signal.SIGKILL)
            except OSError:
                pass
    FLEET_FILE.unlink(missing_ok=True)
    print(f"Torn down {stopped} running microVM instances.")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(prog="hangar", description="HANGAR QNX microVM Fleet CLI")
    sub = parser.add_subparsers(dest="subcommand", required=True)

    p_up = sub.add_parser("up", help="Launch N microVM instances")
    p_up.add_argument("count", type=int, help="Number of virtual ECUs to launch")
    p_up.add_argument("--backend", choices=["firecracker", "qemu"], default="firecracker")
    p_up.add_argument("--kernel", default="build/hangar-qnx-pvh.elf", help="Path to ELF/IFS kernel")
    p_up.add_argument("--mem", type=int, default=64, help="Memory per microVM in MiB")
    p_up.add_argument("--disk-mb", type=int, default=0, help="Per-ECU sparse VirtIO-Blk disk in MiB")
    p_up.add_argument("--net", action="store_true", help="Attach VirtIO-Net MMIO (QEMU user-mode TCP fwd or Firecracker TAP)")
    p_up.add_argument("--timeout", type=float, default=30.0, help="Readiness timeout in seconds")
    p_up.add_argument("--parallel", type=int, default=8, help="Concurrent launch workers")
    p_up.set_defaults(func=cmd_up)

    p_st = sub.add_parser("status", help="Show fleet status")
    p_st.set_defaults(func=cmd_status)

    p_vf = sub.add_parser("verify", help="Verify identity, blk, mount, and net across all ECUs")
    p_vf.add_argument("--junit", default=None, help="Output JUnit XML report path")
    p_vf.set_defaults(func=cmd_verify)

    p_sn = sub.add_parser("snapshot", help="Boot one QNX ECU and save a Firecracker snapshot")
    p_sn.add_argument("--kernel", default="build/hangar-qnx-pvh.elf")
    p_sn.add_argument("--mem", type=int, default=64)
    p_sn.add_argument("--out", default="/tmp/hangar-snap")
    p_sn.set_defaults(func=cmd_snapshot)

    p_rs = sub.add_parser("restore", help="Restore N QNX ECU clones from a Firecracker snapshot")
    p_rs.add_argument("count", type=int)
    p_rs.add_argument("--snap", default="/tmp/hangar-snap")
    p_rs.set_defaults(func=cmd_restore)

    p_dr = sub.add_parser("doctor", help="Check KVM, Firecracker, QEMU, and built QNX images")
    p_dr.set_defaults(func=cmd_doctor)

    p_sh = sub.add_parser("shell", help="Boot one QNX ECU with its console on this terminal")
    p_sh.add_argument("--id", default="ecu-console")
    p_sh.add_argument("--kernel", default="build/hangar-qnx-pvh.elf")
    p_sh.add_argument("--mem", type=int, default=64)
    p_sh.add_argument("--disk-mb", type=int, default=16)
    p_sh.set_defaults(func=cmd_shell)

    p_dn = sub.add_parser("down", help="Stop all microVM instances")
    p_dn.set_defaults(func=cmd_down)

    args = parser.parse_args()
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
