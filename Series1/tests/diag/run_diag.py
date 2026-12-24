#!/usr/bin/env python3
"""Run IBM's Series/1 diagnostic diskettes on the simulator.

Downloads the diskette images from a bitsavers mirror (they are IBM's and are
not kept in this repository), IPLs each bootable one, and reports the code in
the console data lights with its documented meaning.  Then it runs diagnostics
2000, IBM's processor and storage test, 3D01, a floating-point test, 4400, the
4979 display station test, 6400, the 4974 printer test, 5800 and 5820, the 4969
tape tests, F800, the SDLC attachment test, and E800, the asynchronous single-line card
test, with the TTY as IBM's console, and shows what they print.  At last it runs IBM's
configuration program with a 3101 as its console.

Needs only the Python standard library.  See Series1/README.md.
"""

import argparse
import concurrent.futures
import hashlib
import io
import os
import re
import subprocess
import sys
import tempfile
import urllib.request
import zipfile

PATH = "bits/IBM/Series_1/floppy/Diag.zip"
MIRRORS = [
    "https://bitsavers.trailing-edge.com/" + PATH,
    "https://mirrorservice.org/sites/www.bitsavers.org/" + PATH,
]
SHA256 = "0c763ad536958eee95e89a2ac174cf1979de2b06d65b61152139d7efe49a79b9"

BASIC = "Basic Diagnostic 1635001"
VERIFY = "System Verify 1635003"

# image: (diskette, lights after IPL on a system with no alternate console)
# The other images in the archive are not IPL diskettes; they halt with EEEE.
IMAGES = {
    "01": (BASIC, 0x3801), "02": (BASIC, 0x3801), "03": (BASIC, 0x3801),
    "05": (VERIFY, 0x3401), "18": (BASIC, 0x3801), "20": (VERIFY, 0x3401),
    "32": (BASIC, 0x3820), "34": (VERIFY, 0x34CE), "46": (BASIC, 0x3801),
    "48": ("RAM load 6161181", 0), "49": ("RAM load 6161182", 0),
    "50": ("MFA initialization 6031185", 0xE601), "51": ("RAM load 6272066", 0),
}

# MAP Jan 87 (MAP 0021, 3880, 3882) and System Verify guide (MAP 0016)
MEANING = {
    0x3401: "alternate console not usable, use the programmer console (by analogy with 3801)",
    0x34CE: "console on line",
    0x3800: "ready, enter a command",
    0x3801: "alternate console error, use the programmer console",
    0x3805: "program terminated",
    0x3813: "command entered, press Console Interrupt to execute it",
    0x3814: "entry expected",
    0x3820: "alternate console device address and type",
    0x3822: "configuration table does not match system",
    0xE601: "option menu of the MFA initialization diskette",
    0xEEEE: "this diskette cannot be IPLed",
}

STATE = "ex lights,wait,level,iar3,r0-r7"


class DiagError(Exception):
    pass


def get_archive(path):
    """Return the archive's bytes, downloading it to path when absent."""
    if os.path.exists(path):
        with open(path, "rb") as f:
            data = f.read()
        if hashlib.sha256(data).hexdigest() != SHA256:
            raise DiagError("%s does not have the expected checksum" % path)
        return data
    for url in MIRRORS:
        print("Downloading", url)
        try:
            with urllib.request.urlopen(url, timeout=60) as r:
                data = r.read()
        except OSError as e:
            print("  failed:", e)
            continue
        if hashlib.sha256(data).hexdigest() != SHA256:
            print("  failed: wrong checksum")
            continue
        os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
        with open(path + ".tmp", "wb") as f:
            f.write(data)
        os.replace(path + ".tmp", path)
        return data
    raise DiagError("could not download the diskette images")


def expand_imd(d):
    """Expand compressed IMD sectors: SIMH attaches those images read-only,
    and the diagnostics write to their own diskette."""
    i = d.index(b"\x1a") + 1
    out = bytearray(d[:i])
    while i < len(d):
        head, count, size = d[i + 2], d[i + 3], 128 << d[i + 4]
        n = 5 + count * (1 + bool(head & 0x80) + bool(head & 0x40))
        out += d[i:i + n]
        i += n
        for _ in range(count):
            kind = d[i]
            i += 1
            if kind == 0:                               # no data
                out.append(0)
            elif kind & 1:                              # stored in full
                out.append(kind)
                out += d[i:i + size]
                i += size
            else:                                       # one repeated byte
                out.append(kind - 1)
                out += bytes([d[i]]) * size
                i += 1
    return bytes(out)


def simulate(sim, image, commands, timeout, second=None):
    """IPL image, run the commands, return the list of examined states.

    second is another diskette, for the commands to attach as e.imd."""
    with tempfile.TemporaryDirectory() as tmp:
        with open(os.path.join(tmp, "d.imd"), "wb") as f:
            f.write(image)
        if second:
            with open(os.path.join(tmp, "e.imd"), "wb") as f:
                f.write(second)
        script = ["set cpu mode=diagnostic", "set cpu clock=instructions",
                  "on error ignore",
                  "att -q dk0 d.imd", "break 0", "boot dk0", "nobreak all"]
        with open(os.path.join(tmp, "diag.ini"), "w") as f:
            f.write("\n".join(script + commands + ["quit"]) + "\n")
        try:
            p = subprocess.run([sim, "diag.ini"], cwd=tmp, timeout=timeout,
                               stdin=subprocess.DEVNULL, text=True,
                               errors="replace", stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
        except subprocess.TimeoutExpired:
            raise DiagError("simulator still running after %d s" % timeout)
    states = []
    for name, value in re.findall(r"^(\w+):\t([0-9A-F]+)\s*$", p.stdout, re.M):
        if name == "LIGHTS":
            states.append({})
        if states:
            states[-1][name] = int(value, 16)
    if not states:
        raise DiagError("no result from the simulator:\n" + p.stdout[-500:])
    return states, p.stdout


def describe(code):
    return MEANING.get(code, "meaning not found in IBM's manuals")


def run_ipl(sim, name, image, timeout):
    title, expected = IMAGES[name]
    states, out = simulate(sim, image, ["step 8000000", STATE], timeout)
    stopped = "STOP instruction" in out
    s = states[-1]
    code = s["LIGHTS"]
    text = "%s  %-25s %04X  %s" % (name, title, code, describe(code))
    if stopped:
        text = "%s  %-25s STOP instruction, lights %04X" % (name, title, code)
    # 34CE is a timed message, so the processor may be running
    if not (stopped or s["WAIT"] or code == 0x34CE):
        return False, text + "  ** never halted"
    if code != expected:
        return False, text + "  ** expected %04X" % expected
    return True, text


def keys(*entries):
    """Programmer console entries; I is the Console Interrupt key."""
    out = []
    for e in entries:
        out += ["conint", "step 1000000"] if e == "I" else ["dep condata " + e]
    return out


def run_test(sim, image, timeout, limit, program="2000", second=None):
    """Run a diagnostic program with the TTY as IBM's alternate console.

    The diskette must first be told about the TTY (device 00, type 40), from
    the programmer console; it records that on itself.  After another IPL it
    prints its messages.  Keys are from MAP 3880; the replies are F, a value
    and return, and B2000 begins diagnostic 2000.  A program that is on
    another diskette (second) is begun after changing the diskette.
    """
    def value(v):
        return keys("1F", "I", v, "I", "I")
    commands = (
        ["set tty baud=110000", "step 6000000"] +
        keys("6", "I", "I") +                           # to 3822
        value("0300") +                                 # list option menu
        value("0400") + value("0040") +                 # change console: TTY
        keys("0", "I", "I") +                           # no enhanced display
        value("0500") + keys("1", "I", "I") +           # terminate and save
        ["step 5000000", "break 0", "boot dk0", "nobreak all",
         "echo ==CONSOLE", "step 40000000",
         'send "F02\\r"', "step 120000000",             # list the mismatches
         'send "F05\\r"', "step 20000000",              # terminate
         "echo ==TEST"] +
        (["det dk0", "att -q dk0 e.imd", "step 5000000"] if second else []) +
        ['send "B%s\\r"' % program, "step %d000000" % limit, STATE])
    _, out = simulate(sim, image, commands, timeout, second)
    if "==TEST" not in out:
        raise DiagError("no console output:\n" + out[-500:])
    return judge(out, program, limit)


def run_device_test(sim, image, timeout, second, program, follow, setup,
                    answers=(), after=(), good=None, first="3C00"):
    """Run a diagnostic on a device that is off by default.

    IBM's programs test only the devices in the configuration table of their own
    diskette.  So let the unconfigured Basic Diagnostic (image) find the device,
    copy its table to the diskette with its programs (second), IPL again
    and change to that diskette.  The replies are F, a value or 1 for yes and 0
    for no (MAP 3880).  setup turns the device on, answers are its own questions,
    and follow is the program that this one goes on to.  after is what the operator
    does while it runs: a reply, or simulator commands after an exclamation mark.
    good is the message that means success, for a program that has one.
    first is what announces itself first, IBM's diagnostic control program or another.
    Without a program, IPL the second diskette itself, which then has a console.
    """
    def say(text, millions):
        return ['send "%s\\r"' % text, "step %d000000" % millions]

    def insert(name):
        return ["det dk0", "att -q dk0 " + name, "step 5000000"]
    commands = (
        setup + ["set tty baud=110000", "step 6000000"] +
        keys("1F", "I", "0040", "I", "I") +             # console: TTY
        ["break 0", "boot dk0", "nobreak all", "step 20000000"] +
        say("F11", 60) + say("F0040", 40) +             # 2048K; console again
        say("0", 40) + say("0", 120) +                  # no enhanced display, OEMI
        [c for a in answers for c in say(a, 40)] +
        insert("e.imd") + say("1", 100) + say("0", 40) +    # copy the table
        (insert("d.imd") if program else []) +
        ["break 0", "boot dk0", "nobreak all", "echo ==CONSOLE"] +
        ([] if program else ["echo ==TEST"]) + ["step 100000000"] +
        (insert("e.imd") + ["echo ==TEST"] + say("B" + program, 60)
         if program else []) +
        [c for a in after for c in ([a[1:]] if a[0] == "!" else say(a, 60))] +
        [STATE])
    _, out = simulate(sim, image, commands, timeout, second)
    if "==TEST" not in out:
        raise DiagError("no console output:\n" + out[-500:])
    ok, text = judge(out, first, 60, good)
    if ok and "%s LOADED" % follow not in text:
        return False, text.replace("passed", "did not run " + follow, 1)
    return ok, text


def run_3101_console(sim, image, timeout):
    """Configure the Basic Diagnostic with the 3101 on the ACCA as IBM's console.

    The program finds the devices and asks about them; it is good if it gets as far as
    the card that the 3101 is on.  The 3101 is set up as MAP 0031 says, except parity.
    """
    commands = (["set acca enabled", "set acca character", "set acca autolf",
                 "step 6000000"] + keys("1F", "I", "08E8", "I", "I") +
                ["break 0", "boot dk0", "nobreak all", "step 20000000"])
    for a in ("F11", "F08E8", "0", "0"):        # 2048K; console again; no; no OEMI
        commands += ['set acca type="%s"' % a, "set acca key=SEND", "step 60000000"]
    _, out = simulate(sim, image, commands + ["show acca screen", STATE], timeout)
    found = [l.strip("| ") for l in out.split("\n")
             if l.startswith("|3843") and "DT=E8  RID=100E" in l]
    if found:
        return True, "passed, the screen shows:\n       | " + found[0]
    return False, "failed, the screen shows:\n" + "\n".join(
        "       " + l for l in out.split("\n") if l.startswith("|"))


def judge(out, program, limit, good=None):
    """Judge a program by what it printed on IBM's console."""
    out = out.replace("\r", "").split("==CONSOLE", 1)[1]
    # A step can end in the middle of a line that the program is printing; join it again
    out = re.sub(r"\nStep expired[^\n]*\n(?!==|\w+:\t|Goodbye)", "", out)
    lines = [x.rstrip() for x in out.split("\n")
             if x.strip() and not re.match(r"Step expired|\w+:\t", x)]
    lines = lines[:lines.index("Goodbye")] if "Goodbye" in lines else lines
    test = lines[lines.index("==TEST") + 1:]
    text = "\n".join("       | " + x for x in lines if x != "==TEST")
    if not re.search(r"\*\*\* \w%s LOADED" % program, "\n".join(test)):
        verdict = "did not load"
    elif "PT" not in test:                              # program terminated
        verdict = "never finished within %d million instructions" % limit
    elif good and good not in "\n".join(test):
        verdict = "found a fault"
    elif any(re.search("EXCHANGE|ERROR|SWAP" + ("" if good else "|MAP="), x)
             for x in test):
        verdict = "found a fault"
    else:
        return True, "passed\n" + text
    return False, verdict + "\n" + text


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, "..", "..", ".."))
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--sim", default=os.path.join(root, "BIN", "series1"))
    ap.add_argument("--archive", metavar="ZIP", help="where Diag.zip is, or "
                    "is to be kept (default ~/.cache/simh-series1/Diag.zip)",
                    default=os.path.join(os.path.expanduser("~"), ".cache",
                                         "simh-series1", "Diag.zip"))
    ap.add_argument("--images", help="comma-separated, default all bootable",
                    default=",".join(IMAGES))
    ap.add_argument("--no-processor-test", action="store_true")
    ap.add_argument("--limit", type=int, default=400, metavar="M", help=
                    "processor test limit, million instructions (default 400)")
    ap.add_argument("--timeout", type=int, default=300, metavar="SECONDS")
    args = ap.parse_args()

    names = args.images.split(",")
    for n in names:
        if n not in IMAGES:
            ap.error("%s is not a bootable image; choose from %s"
                     % (n, ",".join(IMAGES)))
    sim = os.path.abspath(args.sim)
    if not os.access(sim, os.X_OK):
        ap.error("no simulator at %s; run make series1 first" % sim)

    archive = zipfile.ZipFile(io.BytesIO(get_archive(args.archive)))
    image = {n: expand_imd(archive.read("Diag/S1DIAG/S1D_%s.IMD" % n))
             for n in set(names) | {"01", "04", "06", "16", "32", "50"}}
    jobs = [("IPL", run_ipl, (sim, n, image[n], args.timeout)) for n in names]
    if not args.no_processor_test:
        jobs.append(("Diagnostic 2000 (processor and storage), image 01:",
                     run_test, (sim, image["01"], args.timeout, args.limit)))
        jobs.append(("Diagnostic 3D01 (floating-point division), image 06:",
                     run_test, (sim, image["01"], args.timeout, args.limit,
                                "3D01", image["06"])))
        jobs.append(("Diagnostic 4400 (4979 display station), image 06:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["06"], "4400", "4410",
                                       ["set ds enabled"])))
        jobs.append(("Diagnostic 6400 (4974 printer), image 06:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["06"], "6400", "6401",
                                       ["set lpt enabled",
                                        "att -q -n lpt print.txt"])))
        tape = ["set mt enabled", "set mt1 disabled", "set mt0 capacity=1",
                "att -q -n mt0 t.tap"]
        jobs.append(("Diagnostic 5800 (4969 tape, automatic), image 16:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["16"], "5800", "5810",
                                       tape[:1] + tape[2:] +
                                       ["set mt1 capacity=1",
                                        "att -q -n mt1 u.tap"],
                                       ["F01"] * 3,         # dual density
                                       ["!step 200000000"],
                                       "AUTO RUN IS OK.  * D.A. = 4D")))
        jobs.append(("Diagnostic 5820 (4969 tape, manual), image 16:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["16"], "5820", "5821",
                                       tape, ["F01"],
                                       # MAP 5820 leaves the drive offline, and
                                       # 5821 has the write ring taken out
                                       ["1", "!set mt0 online", "1", "1", "1",
                                        "!det -q mt0", "!att -q -r mt0 t.tap",
                                        "1"],
                                       "GOOD END THIS MAP")))
        jobs.append(("Diagnostic F800 (SDLC attachment), image 04:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["04"], "F800", "F801",
                                       ["set sdlc enabled", "set sdlc wrap"],
                                       ["F8130"])))       # jumpers: MAP 3880-50
        jobs.append(("Diagnostic E800 (asynchronous single-line card), image 04:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["04"], "E800", "E802",
                                       ["set acca enabled"],
                                       ["F8119"])))       # jumpers: MAP 3880-45
        jumpers = ["0"] * 5                                 # its five questions
        jobs.append(("MFA initialization diskette (configure, load), image 50:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["50"], None, "UE6D4",
                                       ["set mfa enabled"], jumpers + ["0"],
                                       ["F00", "F58", "1", "F02", "F03"],
                                       "ALL ADDRESSES LOADED", "E6D4")))
        jobs.append(("Exerciser E6E5 (3101 on the MFA), image 04:",
                     run_device_test, (sim, image["32"], args.timeout,
                                       image["04"], "E6E5", "E6E5",
                                       ["set mfa enabled"],
                                       # terminals: port 0 is a 3101 with RS232C
                                       # and no options, and so are the others
                                       jumpers + ["1", "F01", "0", "0"] +
                                       ["F01"] * 3,
                                       ["F0059", "F0001", "F0003",
                                        "F0059", "F0000"],     # terminate
                                       "RIPPLE PRINT COMPLETE", "E6E5")))
        jobs.append(("Configuration with a 3101 as IBM's console, image 32:",
                     run_3101_console, (sim, image["32"], args.timeout)))

    failures = 0
    with concurrent.futures.ThreadPoolExecutor(
            max_workers=min(4, os.cpu_count() or 1)) as pool:
        running = [(label, pool.submit(f, *a)) for label, f, a in jobs]
        for label, job in running:
            try:
                ok, text = job.result()
            except DiagError as e:
                ok, text = False, str(e)
            failures += not ok
            print("%-4s %s %s" % ("ok" if ok else "FAIL", label, text),
                  flush=True)
    print("%d of %d checks failed" % (failures, len(jobs)))
    return 1 if failures else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except DiagError as e:
        sys.exit("error: %s" % e)
