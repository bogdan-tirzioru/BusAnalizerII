#!/usr/bin/env python3
"""Host-side check of the BA2 gs_usb (SocketCAN) interface (stdlib only, Linux).

Waits for the BusAnalyzerII gs_usb network interfaces (found in /sys by the
USB product string), configures them as listen-only CAN FD receivers with
`ip link`, reads frames from raw CAN sockets for a while and checks them:

- each channel receives at least --min-frames frames;
- the generator's 32-bit little-endian counter in data[0..3] has no gaps
  (BA1 generator_CAN payload), per channel;
- the kernel's rx_dropped / rx_over_errors counters do not grow.

  socketcan_check.py [--wait 20] [--seconds 15] [--bitrate 1000000]
                     [--dbitrate 2000000] [--sample-point 0.875]
                     [--dsample-point 0.8] [--channels both|j4|j5]
                     [--min-frames 1000]
                     [--ip "sudo -n ip"] [--out result.txt]

`ip link set` needs CAP_NET_ADMIN: on the rig the jenkins user runs it
through a sudoers rule (hil/README.md). Exit 0 = pass, 1 = fail,
2 = interfaces not found or not configurable.
"""
import argparse, glob, os, select, shlex, socket, struct, subprocess, time

PRODUCT = "BusAnalyzerII gs_usb"
CHANNELS = 2  # ch0 = J4, ch1 = J5
CAN_RAW_FD_FRAMES = 5
SOL_CAN_RAW = getattr(socket, "SOL_CAN_RAW", 101)
CANFD_MTU = 72
CAN_EFF_FLAG = 0x80000000
CAN_RTR_FLAG = 0x40000000
CAN_ERR_FLAG = 0x20000000


def read(path, default=""):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return default


def find_ifaces():
    """Return [(ifname, channel, usb_dir)] of BA2 gs_usb interfaces."""
    found = []
    for net in glob.glob("/sys/class/net/*"):
        if read(os.path.join(net, "type")) != "280":  # ARPHRD_CAN
            continue
        intf = os.path.realpath(os.path.join(net, "device"))
        usb = os.path.dirname(intf)
        if PRODUCT not in read(os.path.join(usb, "product")):
            continue
        channel = int(read(os.path.join(net, "dev_id"), "0"), 0)
        found.append((os.path.basename(net), channel, usb))
    return sorted(found, key=lambda x: x[1])


def stat(ifname, name):
    return int(read(f"/sys/class/net/{ifname}/statistics/{name}", "0"))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--wait", type=float, default=20.0)
    ap.add_argument("--seconds", type=float, default=15.0)
    ap.add_argument("--bitrate", type=int, default=1000000)
    ap.add_argument("--dbitrate", type=int, default=2000000)
    ap.add_argument("--sample-point", default="0.875")
    ap.add_argument("--dsample-point", default="0.8")
    ap.add_argument("--fd", default="on", choices=["on", "off"])
    ap.add_argument("--channels", default="both", choices=["both", "j4", "j5"],
                    help="which channels to open; the others stay down")
    ap.add_argument("--min-frames", type=int, default=1000)
    ap.add_argument("--ip", default=os.environ.get("HIL_IP_CMD", "sudo -n ip"))
    ap.add_argument("--out")
    a = ap.parse_args()
    lines = []

    def log(msg):
        print(msg, flush=True)
        lines.append(msg)

    def done(rc):
        log("SOCKETCAN RESULT: " + ("PASS" if rc == 0 else "FAIL"))
        if a.out:
            with open(a.out, "w") as f:
                f.write("\n".join(lines) + "\n")
        return rc

    end = time.time() + a.wait
    ifaces = []
    while time.time() < end:
        ifaces = find_ifaces()
        if len(ifaces) >= CHANNELS:
            break
        time.sleep(0.5)
    if len(ifaces) < CHANNELS:
        log(f"ERROR: found {len(ifaces)} BusAnalyzerII gs_usb interface(s) "
            f"{[i[0] for i in ifaces]}, expected {CHANNELS} "
            "(is gs_usb loaded? `sudo modprobe gs_usb`)")
        return done(2)
    usb = ifaces[0][2]
    log(f"USB device {os.path.basename(usb)} "
        f"{read(os.path.join(usb, 'idVendor'))}:{read(os.path.join(usb, 'idProduct'))} "
        f"'{read(os.path.join(usb, 'product'))}' serial {read(os.path.join(usb, 'serial'))} "
        f"speed {read(os.path.join(usb, 'speed'))} Mbit/s")
    if a.channels != "both":
        ifaces = [i for i in ifaces if i[1] == (0 if a.channels == "j4" else 1)]

    ip = shlex.split(a.ip)
    for ifname, ch, _ in ifaces:
        cmds = [["link", "set", "dev", ifname, "down"],
                ["link", "set", "dev", ifname, "type", "can",
                 "bitrate", str(a.bitrate), "sample-point", a.sample_point]
                + (["dbitrate", str(a.dbitrate), "dsample-point", a.dsample_point]
                   if a.fd == "on" else [])
                + ["fd", a.fd, "listen-only", "on"],
                ["link", "set", "dev", ifname, "up"]]
        for c in cmds:
            r = subprocess.run(ip + c, capture_output=True, text=True)
            if r.returncode != 0:
                log(f"ERROR: {' '.join(ip + c)} -> rc {r.returncode}: "
                    f"{(r.stderr or r.stdout).strip()}")
                return done(2)
        log(f"{ifname}: gs_usb ch{ch} ({'J4' if ch == 0 else 'J5'}) up, "
            f"{a.bitrate}/{a.dbitrate if a.fd == 'on' else '-'} bit/s fd {a.fd} listen-only")

    socks = {}
    st = {}
    for ifname, ch, _ in ifaces:
        s = socket.socket(socket.AF_CAN, socket.SOCK_RAW, socket.CAN_RAW)
        s.setsockopt(SOL_CAN_RAW, CAN_RAW_FD_FRAMES, 1)
        s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8 << 20)
        s.bind((ifname,))
        s.setblocking(False)
        socks[s] = ifname
        st[ifname] = dict(ch=ch, frames=0, fd=0, brs=0, gaps=0, missing=0,
                          errframes=0, expect=None, ids=set(),
                          drop0=stat(ifname, "rx_dropped"),
                          over0=stat(ifname, "rx_over_errors"))

    t_end = time.time() + a.seconds
    while True:
        left = t_end - time.time()
        if left <= 0:
            break
        rd, _, _ = select.select(list(socks), [], [], min(left, 0.5))
        for s in rd:
            ifname = socks[s]
            d = st[ifname]
            while True:
                try:
                    buf = s.recv(CANFD_MTU)
                except BlockingIOError:
                    break
                can_id, length, flags = struct.unpack_from("=IBB", buf)
                if can_id & CAN_ERR_FLAG:
                    d["errframes"] += 1
                    continue
                d["frames"] += 1
                d["ids"].add(can_id & (0x1FFFFFFF if can_id & CAN_EFF_FLAG else 0x7FF))
                if len(buf) == CANFD_MTU:
                    d["fd"] += 1
                    if flags & 0x01:  # CANFD_BRS
                        d["brs"] += 1
                if length >= 4 and not (can_id & CAN_RTR_FLAG):
                    counter = struct.unpack_from("<I", buf, 8)[0]
                    if d["expect"] is not None and counter != d["expect"]:
                        d["gaps"] += 1
                        d["missing"] += (counter - d["expect"]) & 0xFFFFFFFF
                    d["expect"] = (counter + 1) & 0xFFFFFFFF

    rc = 0
    for ifname, d in st.items():
        drop = stat(ifname, "rx_dropped") - d["drop0"]
        over = stat(ifname, "rx_over_errors") - d["over0"]
        ok = (d["frames"] >= a.min_frames and d["gaps"] == 0
              and drop == 0 and over == 0)
        rc |= 0 if ok else 1
        log(f"{ifname} ch{d['ch']} ({'J4' if d['ch'] == 0 else 'J5'}): "
            f"frames={d['frames']} ({d['frames'] / a.seconds:.0f}/s) fd={d['fd']} "
            f"brs={d['brs']} ids={sorted(hex(i) for i in d['ids'])[:4]} "
            f"gaps={d['gaps']} missing={d['missing']} errframes={d['errframes']} "
            f"rx_dropped=+{drop} rx_over=+{over} -> {'PASS' if ok else 'FAIL'}")

    for ifname in st:
        subprocess.run(ip + ["link", "set", "dev", ifname, "down"],
                       capture_output=True)
    return done(rc)


if __name__ == "__main__":
    raise SystemExit(main())
