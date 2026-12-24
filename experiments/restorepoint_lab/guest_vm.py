"""Private QEMU stdio evidence for the isolated guest experiments."""

import json
import os
import subprocess
from threading import Thread
from time import monotonic, sleep

CAP_ID = "seedre-guest-events"


def observed_reset(returncode, timed_out, records):
    """A successful process exit alone does not prove a guest reboot."""
    if timed_out or returncode != 0:
        return False
    ready = False
    shutdowns = []
    for record in records:
        if record.get("id") == CAP_ID and record.get("return") == {}:
            ready = True
        event = record.get("event")
        if event in ("GUEST_PANICKED", "WATCHDOG"):
            return False
        if event == "SHUTDOWN":
            if not ready:
                return False
            shutdowns.append(record.get("data"))
    return (
        len(shutdowns) == 1 and isinstance(shutdowns[0], dict)
        and shutdowns[0].get("guest") is True and shutdowns[0].get("reason") == "guest-reset"
    )


def _wait_for_guest(proc, timeout, stop_on):
    if stop_on is None:
        proc.wait(timeout=timeout)
        return False
    serial, checkpoint = stop_on
    deadline = monotonic() + timeout
    while proc.poll() is None:
        if monotonic() >= deadline:
            raise subprocess.TimeoutExpired(proc.args, timeout)
        try:
            lines = serial.read_text(encoding="utf-8", errors="replace").splitlines()
        except (FileNotFoundError, PermissionError):
            lines = ()
        if checkpoint in lines and proc.poll() is None:
            proc.kill()
            return True
        sleep(0.1)
    return False


def run_qmp(work, phase, argv, timeout, *, stop_on=None):
    """Use one stdio pipe; no monitor listener or guest NIC is added."""
    records = []
    transcript = work / (phase + "-qmp.jsonl")
    diagnostics = work / (phase + "-qemu.log")
    with transcript.open("xb") as trace, diagnostics.open("xb") as errors:
        start = monotonic()
        proc = subprocess.Popen([*(str(x) for x in argv), "-qmp", "stdio"], cwd=work,
                                env=dict(os.environ, TEMP=str(work), TMP=str(work)),
                                stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=errors,
                                creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

        def receive():
            for line in proc.stdout:
                trace.write(line)
                trace.flush()
                try:
                    record = json.loads(line)
                except (UnicodeError, ValueError):
                    continue
                if not isinstance(record, dict):
                    continue
                records.append(record)
                if "QMP" in record:
                    try:
                        proc.stdin.write(json.dumps({"execute": "qmp_capabilities", "id": CAP_ID}).encode("ascii") + b"\n")
                        proc.stdin.flush()
                    except OSError:
                        pass

        reader = Thread(target=receive, daemon=True)
        reader.start()
        timed_out = False
        checkpoint_cut = False
        try:
            checkpoint_cut = _wait_for_guest(proc, timeout, stop_on)
        except subprocess.TimeoutExpired:
            timed_out = True
        finally:
            if proc.poll() is None:
                proc.kill()
            proc.wait(timeout=15)
            reader.join(10)
            proc.stdin.close()
            if reader.is_alive():
                raise RuntimeError(f"could not finish the private QMP transcript: {transcript}")
            proc.stdout.close()

    return dict(returncode=proc.returncode, timed_out=timed_out,
                seconds=round(monotonic() - start, 3),
                checkpoint_cut=checkpoint_cut,
                guest_reset=observed_reset(proc.returncode, timed_out, records),
                events=[item for item in records if "event" in item])
