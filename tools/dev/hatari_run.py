#!/usr/bin/env python3
"""Run the firmware in Hatari with an emulated Multi-device (EmuMD), headless,
scripted and logged, one folder per run.

Usage: hatari_run.py [--machine st|ste|megast|megaste|tt|falcon] [--memsize MB] [--sound] [--record]
                     [--expect FILE] [--parse FILE] [--name NAME]
                     [--trace FLAGS] [--realtime] [--step-time S]
                     [--firmware FILE.mdfw] [--build] [--sd DIR] [--md-option KEY=VALUE]

The firmware is the host build EmuMD makes of rp/src (emu/README.md):
build/md-console.mdfw by default, built first with --build. Paths default to
this repository's own, and the environment overrides them: HATARI, EmuMD's
Hatari (tools/dev/build_hatari_fork.sh builds it into
tools/dev/builds/emumd-cache); TOS_STE, TOS 1.62 (emu/tos/tos162uk.img), for
every machine unless TOS_ST (emu/tos/tos104uk.img, if linked) is there for the
ST and Mega ST, and TOS_MSTE (emu/tos/tos206us.img) for the Mega STE, which
TOS 1.62 does not boot, TOS_TT (emu/tos/tos306uk.img) for the TT and
TOS_FALCON (emu/tos/tos404.img) for the Falcon; RUNS, where run folders go (tools/dev/logs/runs,
gitignored). Each run gets <RUNS>/<date>-<machine>[-name]/:

  command.txt  the Hatari command line
  hatari.out   everything Hatari printed: its log, the firmware's (DPRINTF,
               unless --quiet-firmware), traces and debugger output
  shots/       a screenshot per `shot` step, on failure, and at the end
  sd/          the emulated microSD card: empty, or a copy of --sd
  result.txt   PASS or FAIL, the steps reached, the PC at the end

The expectations file has one step per line ('#' starts a comment):

  expect <name> <regex>   a line of Hatari's output matching <regex>, within
                          --step-time seconds
  quiet <name> <seconds>  no new output for <seconds>
  key <key>               press and release a key: space, return, esc, f1-f10,
                          0-9, up/down/left/right, or an ST scan code (0x39)
  hold <key> <seconds>    hold a key down
  combo <key> <key>...    press keys down in order, then release them in
                          reverse (lshift, control, alternate, or scan codes)
  fire [seconds]          joystick 1's fire: Hatari's right mouse button, which
                          it hands to joystick 1 while the game has the mouse
                          off (the same wire on a real ST); default 0.2 s
  mouse <dx> <dy>         move the mouse by dx, dy ST pixels
  click [seconds]         the left mouse button; default 0.2 s
  debug <command>         a Hatari debugger command; {run} is the run folder
  stage <file>            copy a debugger command file from tools/dev/scripts/
                          into the run folder, {run} in it replaced by the run
                          folder's path, so `:file {run}/<file>` runs it and the
                          relative paths it saves to land in the run folder
  reset warm|cold         reset the ST: warm keeps the Multi-device powered (the
                          RP keeps its state), cold powers it off and on
  select tap              press the Multi-device's SELECT briefly
                          (EMU_SELECT_FILE; md-console's stand-in acts on it
                          during a launch)
  shot <name>             a screenshot, shots/<name>.png
  sleep <seconds>
  video                   start (or stop) recording run.avi, picture and sound, with --record
  record <name>           start recording the sound to <name>.wav in the run
                          folder (needs --sound); `record` with no name stops

Key events reach the ST's keyboard (the IKBD), not the joystick: Hatari's
keyboard joystick reads host keys, which a headless run has none of. Fire
goes through the right mouse button (above).

Without --expect the run waits 30 s and takes a screenshot. --parse hands
Hatari a debugger script at start (breakpoints with :file command files);
the script and the files it names are copied into the run folder and run
from there, so relative paths they save to land in the run folder. Hatari's
own debugger is documented in its debugger.html. Standard library only.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
DEFAULTS = {"HATARI": HERE / "builds" / "emumd-cache" / "hatari-fork" / "build" / "src" / "hatari",
            "TOS_STE": REPO / "emu" / "tos" / "tos162uk.img",
            "TOS_ST": REPO / "emu" / "tos" / "tos104uk.img",
            "TOS_MSTE": REPO / "emu" / "tos" / "tos206us.img",
            "TOS_TT": REPO / "emu" / "tos" / "tos306uk.img",
            "TOS_FALCON": REPO / "emu" / "tos" / "tos404.img",
            "RUNS": HERE / "logs" / "runs"}
MACHINES = {"st": ("st", "TOS_ST"), "megast": ("megast", "TOS_ST"),
            "ste": ("ste", "TOS_STE"), "megaste": ("megaste", "TOS_MSTE"),
            "tt": ("tt", "TOS_TT"), "falcon": ("falcon", "TOS_FALCON")}
MDFW = HERE / "mdfw.sh"
KEYS = {"space": 0x39, "return": 0x1C, "esc": 0x01, "backspace": 0x0E, "tab": 0x0F,
        "up": 0x48, "down": 0x50, "left": 0x4B, "right": 0x4D, "help": 0x62, "undo": 0x61,
        "lshift": 0x2A, "control": 0x1D, "alternate": 0x38}
KEYS.update({f"f{n}": 0x3A + n for n in range(1, 11)})
KEYS.update({str(n): 0x01 + n for n in range(1, 10)})
KEYS["0"] = 0x0B
DEFAULT_STEPS = [("sleep", "30"), ("shot", "screen")]
PC_LINE = re.compile(r"^Next PC: [0-9a-fA-F]+")
FILE_OPT = re.compile(r":file\s+(\S+)")


def load_cfg() -> dict[str, str]:
    """The defaults above, each overridden by the environment; a TOS image that
    is not there is left out (TOS 1.62 then serves the ST too)."""
    cfg = {}
    for key, default in DEFAULTS.items():
        value = os.environ.get(key) or str(default)
        if key.startswith("TOS_") and not os.path.isfile(value):
            continue
        cfg[key] = os.path.expanduser(value)
    return cfg


class Output:
    """Hatari's output, read from a pseudo-terminal line by line as it comes."""

    def __init__(self, fd: int, path: Path):
        self.lines: list[str] = []
        self.cursor = 0
        self.lock = threading.Lock()
        self.file = open(path, "w")
        threading.Thread(target=self._read, args=(fd,), daemon=True).start()

    def _read(self, fd: int) -> None:
        buf = b""
        while True:
            try:
                chunk = os.read(fd, 4096)
            except OSError:
                break
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                text = line.decode("latin-1").rstrip("\r")
                with self.lock:
                    self.lines.append(text)
                self.file.write(text + "\n")
                self.file.flush()

    def wait_for(self, regex: re.Pattern, timeout: float) -> str | None:
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                while self.cursor < len(self.lines):
                    line = self.lines[self.cursor]
                    self.cursor += 1
                    if regex.search(line):
                        return line
            time.sleep(0.05)
        return None

    def wait_quiet(self, seconds: float, timeout: float) -> bool:
        end = time.time() + timeout
        while time.time() < end:
            with self.lock:
                n = len(self.lines)
            time.sleep(seconds)
            with self.lock:
                if len(self.lines) == n:
                    return True
        return False


def keycode(key: str) -> int:
    if key.lower() in KEYS:
        return KEYS[key.lower()]
    try:
        return int(key, 0)
    except ValueError:
        sys.exit(f"error: unknown key {key!r}")


def parse_steps(path: Path) -> list[tuple[str, ...]]:
    steps = []
    for n, raw in enumerate(path.read_text().splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        kind, _, rest = line.partition(" ")
        rest = rest.strip()
        if kind == "expect":
            name, _, regex = rest.partition(" ")
            re.compile(regex.strip())
            steps.append((kind, name, regex.strip()))
        elif kind == "quiet":
            name, _, secs = rest.partition(" ")
            steps.append((kind, name, str(float(secs))))
        elif kind == "hold":
            what, _, secs = rest.rpartition(" ")
            float(secs)
            keycode(what)
            steps.append((kind, what, secs))
        elif kind == "combo":
            keys = rest.split()
            if len(keys) < 2:
                sys.exit(f"error: {path}:{n}: combo needs two keys or more")
            for k in keys:
                keycode(k)
            steps.append((kind, *keys))
        elif kind == "fire":
            steps.append((kind, str(float(rest or 0.2))))
        elif kind == "record":
            steps.append((kind, rest))
        elif kind == "click":
            steps.append((kind, str(float(rest or 0.2))))
        elif kind == "reset":
            if rest not in ("warm", "cold"):
                sys.exit(f"error: {path}:{n}: reset warm or reset cold")
            steps.append((kind, rest))
        elif kind == "mouse":
            dx, dy = rest.split()
            steps.append((kind, str(int(dx)), str(int(dy))))
        elif kind == "video":
            steps.append((kind,))
        elif kind == "select":
            if rest != "tap":
                sys.exit(f"error: {path}:{n}: select tap")
            steps.append((kind, rest))
        elif kind in ("key", "shot", "sleep", "debug", "stage"):
            if kind == "key":
                keycode(rest)
            if kind == "sleep":
                float(rest)
            steps.append((kind, rest))
        else:
            sys.exit(f"error: {path}:{n}: unknown step {kind!r}")
    return steps


def stage_debugger_script(script: Path, run_dir: Path) -> str:
    """Copy a debugger script and the :file command files it names (in turn)
    into the run folder, each pointing at the copies."""
    text = script.read_text()
    for name in set(FILE_OPT.findall(text)):
        src = Path(name) if Path(name).is_absolute() else script.parent / name
        if not src.is_file():
            sys.exit(f"error: {script}: no such :file {name}")
        text = text.replace(f":file {name}", f":file {stage_debugger_script(src, run_dir)}")
    staged = run_dir / script.name
    staged.write_text(text)
    return str(staged)


def cpu_fault(log: str) -> str | None:
    """What fails a run whatever its script says: the script reads the firmware's log, and the RP goes
    on when the ST's CPU has halted."""
    if "Halt dialog invoked" in log:
        return "the ST's CPU halted (a double bus error)"
    if re.search(r"Bus Error writing at address \$1000000,", log):
        return "TOS tested TT RAM that is not there (--addr24)"
    return None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--machine", default="ste", choices=sorted(MACHINES))
    ap.add_argument("--memsize", type=int, help="ST RAM in MB; 0 is 512 KB (default 1; 4 on a TT or a Falcon)")
    ap.add_argument("--cold-boot", action="store_true",
                    help="TOS's whole cold start, its memory test included (skipped otherwise)")
    ap.add_argument("--layout", help="the keyboard in a TT's or a Falcon's NVRAM (de, fr, uk, ...)")
    ap.add_argument("--monitor", choices=["rgb", "vga", "tv", "mono"],
                    help="default rgb; vga on a TT, whose colour monitor it is")
    ap.add_argument("--sound", action="store_true", help="emulate sound output (to a dummy audio driver)")
    ap.add_argument("--record", action="store_true",
                    help="record the whole run, picture and sound, as run.avi in the run folder "
                         "(at the ST's 50 frames a second, whatever the host's speed; implies --sound)")
    ap.add_argument("--expect", type=Path, help="expectations file")
    ap.add_argument("--parse", type=Path, help="Hatari debugger script, run at start")
    ap.add_argument("--name", default="", help="suffix for the run folder")
    ap.add_argument("--trace", default="", help="Hatari trace flags (see hatari --trace help)")
    ap.add_argument("--realtime", action="store_true", help="no fast-forward")
    ap.add_argument("--step-time", type=float, default=60, help="seconds a step may take")
    ap.add_argument("--key-hold", type=float, default=0.1, help="host seconds after a key step")
    ap.add_argument("--firmware", type=Path, default=REPO / "build" / "md-console.mdfw",
                    help="the .mdfw to run (default build/md-console.mdfw)")
    ap.add_argument("--build", action="store_true", help="build the .mdfw first (mdfw build)")
    ap.add_argument("--sd", type=Path, help="a folder copied as the run's microSD card")
    ap.add_argument("--quiet-firmware", action="store_true", help="leave out the firmware's log")
    ap.add_argument("--md-option", action="append", default=[], metavar="KEY=VALUE",
                    help="an EmuMD option, repeatable (wifi=off, wifi=badauth, ...: "
                         "emu/emumd/docs/GUIDE.md)")
    ap.add_argument("--log-root", type=Path, help="where run folders go (default RUNS)")
    args = ap.parse_args()

    cfg = load_cfg()
    machine, tos_key = MACHINES[args.machine]
    memsize = args.memsize if args.memsize is not None else 4 if args.machine in ("tt", "falcon") else 1
    hatari = cfg.get("HATARI", "hatari")
    # TOS 1.62 everywhere unless the ST's own is given.
    tos = cfg.get(tos_key) or cfg.get("TOS_STE", "")
    if args.build:
        subprocess.run([str(MDFW), "build"], cwd=REPO, check=True)
    for p in (hatari, tos, args.firmware):
        if not Path(p).is_file():
            sys.exit(f"error: not found: {p} (emu/README.md: the Hatari fork, the TOS links)")
    steps = parse_steps(args.expect) if args.expect else DEFAULT_STEPS

    stamp = time.strftime("%Y%m%d-%H%M%S")
    label = args.machine + (f"-{args.name}" if args.name else "")
    log_root = args.log_root or Path(cfg["RUNS"])
    run_dir = (log_root / f"{stamp}-{label}").resolve()
    for sub in ("shots", "home"):
        (run_dir / sub).mkdir(parents=True)
    sd = run_dir / "sd"
    if args.sd:
        shutil.copytree(args.sd, sd)
    else:
        sd.mkdir()
    # No GEMDOS drive, so the firmware's cartridge boots (emu/README.md); no
    # borders: the screenshots are the ST's 320x200 picture.
    cmd = [hatari, "--machine", machine, "--tos", tos, "--memsize", str(memsize),
           "--monitor", args.monitor or ("vga" if args.machine == "tt" else "rgb"), "--sound", "44100" if args.sound else "off", "--confirm-quit", "false",
           "--fast-forward", "no" if args.realtime else "yes", "--fast-boot", "off" if args.cold_boot else "on",
           "--statusbar", "false", "--drive-led", "false", "--borders", "off",
           "--harddrive", "none", "--md-sd", str(sd),
           "--md-verbose", "off" if args.quiet_firmware else "on",
           # Every log line as it comes: by default Hatari holds back a line identical to the one
           # before (to count repeats), so the second of two equal firmware lines arrives late.
           "--msg-repeat",
           "--screenshot-dir", str(run_dir / "shots")]
    if args.record:
        # run.avi from the start, or from the script's first `video` step (on a plain ST with
        # TOS 1.04, a recording started at power-on stays on the boot screen's blank frame).
        cmd[cmd.index("--sound") + 1] = "44100"
        cmd += ["--avi-fps", "50", "--avi-vcodec", "png", "--png-level", "1",
                "--avi-file", str(run_dir / "run.avi")]
        if not any(st[0] == "video" for st in steps):
            cmd += ["--avirecord"]
    if args.machine == "tt":
        # A TT has 32-bit addresses. With 24, address 0 shows again at $1000000:
        # TOS takes it for TT RAM, its memory test writes there and the CPU halts.
        cmd += ["--addr24", "off"]
    if args.layout:
        cmd += ["--layout", args.layout]
    for o in args.md_option:
        cmd += ["--md-option", o]
    if args.trace:
        cmd += ["--trace", args.trace]
    if args.parse:
        cmd += ["--parse", stage_debugger_script(args.parse, run_dir)]
    cmd += ["--md-firmware", str(Path(args.firmware).resolve())]

    # macOS caps a Unix socket path at 104 bytes; keep it short.
    sock_dir = tempfile.mkdtemp(prefix="mdc", dir="/tmp")
    sock_path = os.path.join(sock_dir, "ctl.sock")
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(sock_path)
    server.listen(1)
    server.settimeout(20)
    cmd += ["--control-socket", sock_path]

    # A private HOME, or Hatari loads the user's saved configuration; headless.
    # EMU_SELECT_FILE: a "select" step writes "tap" there, and the
    # firmware's EmuMD stand-in (emu/template_extra.c) presses SELECT so.
    env = dict(os.environ, HOME=str(run_dir / "home"), SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy",
               EMU_SELECT_FILE=str(run_dir / "select"))
    (run_dir / "command.txt").write_text(" ".join(f"'{c}'" if " " in c else c for c in cmd) + "\n")
    master, slave = os.openpty()
    start = time.time()
    proc = subprocess.Popen(cmd, env=env, cwd=run_dir, stdin=subprocess.DEVNULL, stdout=slave, stderr=slave)
    os.close(slave)
    out = Output(master, run_dir / "hatari.out")
    print(f"{label}: {run_dir}", flush=True)

    reached: list[str] = []
    failure = None
    conn = None
    pc_line = None

    def say(text: str) -> None:
        print(f"  [{time.time() - start:6.1f}s] {text}", flush=True)

    def command(text: str) -> None:
        conn.sendall((text + "\n").encode())

    def shot(name: str) -> Path | None:
        shots = run_dir / "shots"
        before = set(os.listdir(shots))
        time.sleep(0.3)  # fast-forward skips frames: let one render
        command("hatari-shortcut screenshot")
        end = time.time() + 5
        while time.time() < end:
            new = [f for f in os.listdir(shots) if f not in before]
            if new:
                time.sleep(0.2)
                path = shots / f"{name}.png"
                os.replace(shots / new[0], path)
                return path
            time.sleep(0.05)
        return None

    try:
        conn, _ = server.accept()
        for step in steps:
            kind = step[0]
            if proc.poll() is not None:
                failure = f"Hatari exited ({proc.returncode}) before step {' '.join(step)}"
                break
            if kind == "expect":
                _, name, regex = step
                line = out.wait_for(re.compile(regex), args.step_time)
                if line is None:
                    failure = f"step {name}: no line matching {regex!r} within {args.step_time:g} s"
                    break
                reached.append(name)
                say(f"{name}: {line.strip()[:110]}")
            elif kind == "quiet":
                _, name, secs = step
                if not out.wait_quiet(float(secs), args.step_time):
                    failure = f"step {name}: output never stopped for {secs} s"
                    break
                reached.append(name)
                say(f"{name}: quiet for {float(secs):g} s")
            elif kind == "key":
                # Pressed and released together: in fast-forward a host-timed
                # hold is seconds of the ST's time, and the firmware's ESC exit
                # wants the release within 200 ms.
                code = f"0x{keycode(step[1]):02x}"  # always hex: "1" would type a 1
                command(f"hatari-event keypress {code}")
                time.sleep(args.key_hold)
                say(f"key {step[1]}")
            elif kind == "combo":
                codes = [f"0x{keycode(k):02x}" for k in step[1:]]
                for code in codes:
                    command(f"hatari-event keydown {code}")
                    time.sleep(0.05)
                for code in reversed(codes):
                    command(f"hatari-event keyup {code}")
                    time.sleep(0.05)
                time.sleep(args.key_hold)
                say("combo " + " ".join(step[1:]))
            elif kind == "hold":
                code = f"0x{keycode(step[1]):02x}"
                command(f"hatari-event keydown {code}")
                time.sleep(float(step[2]))
                command(f"hatari-event keyup {code}")
                say(f"hold {step[1]} {step[2]} s")
            elif kind == "select":
                # Written aside and renamed: the firmware polls for the file
                # and must never find it empty.
                (run_dir / "select.tmp").write_text(step[1])
                os.replace(run_dir / "select.tmp", run_dir / "select")
                say(f"select {step[1]}")
            elif kind == "fire":
                command("hatari-event rightdown")
                time.sleep(float(step[1]))
                command("hatari-event rightup")
                say(f"fire {step[1]} s")
            elif kind == "click":
                command("hatari-event leftdown")
                time.sleep(float(step[1]))
                command("hatari-event leftup")
                say(f"click {step[1]} s")
            elif kind == "reset":
                command(f"hatari-shortcut {step[1]}reset")
                say(f"{step[1]} reset")
            elif kind == "mouse":
                command(f"hatari-event mousemove {step[1]} {step[2]}")
                say(f"mouse {step[1]} {step[2]}")
            elif kind == "debug":
                text = step[1].replace("{run}", str(run_dir))
                command(f"hatari-debug {text}")
                say(f"debug {text}")
            elif kind == "stage":
                src = HERE / "scripts" / step[1]
                (run_dir / src.name).write_text(src.read_text().replace("{run}", str(run_dir)))
                say(f"staged {src.name}")
            elif kind == "shot":
                path = shot(step[1])
                say(f"screenshot {path.name if path else '(none)'}")
                if path is None:
                    failure = f"shot {step[1]}: Hatari gave no screenshot"
                    break
            elif kind == "sleep":
                time.sleep(float(step[1]))
            elif kind == "video":
                if args.record:
                    command("hatari-shortcut recanim")
                    say("video recording toggled")
            elif kind == "record":
                if step[1]:
                    wav = run_dir / f"{step[1]}.wav"
                    command(f"hatari-path soundout {wav}")
                    command("hatari-shortcut recsound")
                    say(f"recording {wav.name}")
                else:
                    command("hatari-shortcut recsound")
                    say("recording stopped")
    except (OSError, socket.timeout) as err:
        failure = f"control socket: {err}"
    finally:
        if conn is not None:
            try:
                if failure:
                    shot("fail")
                shot("end")
                out.cursor = len(out.lines)
                command("hatari-debug r")
                pc_line = out.wait_for(PC_LINE, 5)
                command("hatari-shortcut quit")
            except OSError:
                pass
        try:
            proc.wait(10)
        except subprocess.TimeoutExpired:
            proc.send_signal(signal.SIGTERM)
            try:
                proc.wait(5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(5)
        server.close()
        shutil.rmtree(sock_dir, ignore_errors=True)
        time.sleep(0.3)

    if proc.poll() is None:
        failure = (failure + "; " if failure else "") + "Hatari still running"
    fault = cpu_fault((run_dir / "hatari.out").read_text(errors="replace"))
    if fault:
        failure = fault + (f"; {failure}" if failure else "")
    wall = time.time() - start
    expected = [s[1] for s in steps if s[0] in ("expect", "quiet")]
    verdict = "FAIL" if failure else "PASS"
    summary = (f"{verdict} {label}: {len(reached)}/{len(expected)} steps"
               + (f", last {reached[-1]}" if reached else "") + f", {wall:.1f} s")
    (run_dir / "result.txt").write_text(
        summary + "\n" + (f"failure: {failure}\n" if failure else "")
        + "".join(f"reached: {r}\n" for r in reached)
        + (f"at the end: {pc_line.strip()}\n" if pc_line else ""))
    print(summary)
    if failure:
        print(f"  {failure}")
    return 1 if failure else 0


if __name__ == "__main__":
    sys.exit(main())
