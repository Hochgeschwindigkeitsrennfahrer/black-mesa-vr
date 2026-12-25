#!/usr/bin/env python3
"""thread-counters.py <process name> <thread name> [seconds] [gap ms]: processor counters of one thread, burst by burst.

Says why the same work takes longer in one place than in another. One line per burst of work (wall time from the first to
the last millisecond in which the thread ran):
  cpu    time it was on a core; wall much more than cpu = it had to wait for one
  GHz    cycles per cpu time; low = slow clock or an efficiency core
  IPC    instructions per cycle; low with the same instructions = the core is shared (hyper-threading) or the caches are full
  instr  instructions in millions: the same work has the same number (a 32-bit build has its own)
Needs kernel.perf_event_paranoid <= 2 and the thread's own user; no root, no perf package. Intel P and E cores are counted apart.
"""
import ctypes, os, struct, sys, time

libc = ctypes.CDLL(None, use_errno=True)
NR = {"x86_64": 298}[os.uname().machine]


def pmu(name):
    try:
        return int(open(f"/sys/bus/event_source/devices/{name}/type").read())
    except OSError:
        return None


def open_event(tid, typ, config):
    # perf_event_attr: type, size, config, period, sample_type, read_format, flags (exclude_kernel | exclude_hv)
    flags = (1 << 5) | (1 << 6)
    attr = struct.pack("IIQQQQQ", typ, 128, config, 0, 0, 0, flags).ljust(128, b"\0")
    fd = libc.syscall(NR, attr, tid, -1, -1, 0)
    if fd < 0:
        e = ctypes.get_errno()
        raise OSError(e, os.strerror(e))
    return fd


def value(fd):   # as counted: a P core's counter stands still on an E core, that is no gap to fill in
    return struct.unpack("Q", os.read(fd, 8))[0]


def sched(pid, tid):   # ms it was ready to run but had no core, times it lost its core to another, the core it is on
    wait = int(open(f"/proc/{pid}/task/{tid}/schedstat").read().split()[1]) / 1e6
    lost = int([l for l in open(f"/proc/{pid}/task/{tid}/status") if l.startswith("nonvoluntary")][0].split()[1])
    return wait, lost, int(open(f"/proc/{pid}/task/{tid}/stat").read().rsplit(")", 1)[1].split()[36])


def find(proc, thread):
    for p in filter(str.isdigit, os.listdir("/proc")):
        try:
            if open(f"/proc/{p}/comm").read().strip() != proc:
                continue
            for t in os.listdir(f"/proc/{p}/task"):
                if open(f"/proc/{p}/task/{t}/comm").read().strip() == thread:
                    return int(p), int(t)
        except OSError:
            pass
    return None


def main():
    proc, thread = sys.argv[1], sys.argv[2]
    secs = float(sys.argv[3]) if len(sys.argv) > 3 else 60
    gap = float(sys.argv[4]) if len(sys.argv) > 4 else 8
    end = time.time() + secs
    while not (at := find(proc, thread)):
        if time.time() > end:
            sys.exit(f"no thread {thread!r} in a process {proc!r}")
        time.sleep(0.05)
    pid, tid = at
    print(f"{proc} {pid}, thread {thread} {tid}", flush=True)
    core, atom = pmu("cpu_core"), pmu("cpu_atom")
    kinds = [("P", core << 32), ("E", atom << 32)] if core and atom else [("", 0)]
    ev = {("clock", ""): open_event(tid, 1, 1)}
    for k, high in kinds:
        ev["cycles", k] = open_event(tid, 0, high | 0)
        ev["instr", k] = open_event(tid, 0, high | 1)
        ev["miss", k] = open_event(tid, 0, high | 3)
    def read():
        d = {k: value(f) for k, f in ev.items()}
        d["wait"], d["lost"], d["on"] = sched(pid, tid)
        return d
    was, burst, last = read(), None, 0.0
    t_was = time.perf_counter()

    def show(b):
        d = {k: b["to"][k] - b["from"][k] for k in b["to"]}
        cpu = d["clock", ""] / 1e6
        if cpu < 1:
            return
        cyc, ins, miss = (sum(d[n, k] for k, _ in kinds) for n in ("cycles", "instr", "miss"))
        slow = f", {100 * d['cycles', 'E'] / cyc:.0f} % on slow cores" if len(kinds) > 1 and cyc else ""
        print(f"{time.strftime('%T')} wall {1000 * (b['t1'] - b['t0']):6.1f} ms cpu {cpu:6.1f} ms  {cyc / max(cpu, 1e-9) / 1e6:.2f} GHz  IPC {ins / max(cyc, 1):.2f}  "
              f"instr {ins / 1e6:6.1f} M  cache misses {miss / 1e3:4.0f} k  no core for {d['wait']:.1f} ms, lost it {d['lost']}x, cores {' '.join(map(str, b['cores']))}{slow}", flush=True)

    while time.time() < end:
        time.sleep(0.001)
        try:
            now = read()
        except OSError:
            break
        t = time.perf_counter()
        if now["clock", ""] - was["clock", ""] > 2e4:
            if burst is None:
                burst = {"t0": t_was, "from": was, "cores": []}
            burst["t1"], burst["to"], last = t, now, t
            if now["on"] not in burst["cores"][-1:]:
                burst["cores"].append(now["on"])
        elif burst and (t - last) * 1000 > gap:
            show(burst)
            burst = None
        if not os.path.exists(f"/proc/{pid}/task/{tid}"):
            break
        was, t_was = now, t
    if burst:
        show(burst)


main()
