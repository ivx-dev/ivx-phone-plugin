"""A private D-Bus for the phone's unit tests: dbus-daemon with a configuration of its own, on a socket in a folder of
the test's own. Never the system bus, never the person's session bus.

    python3 privbus.py DIR          starts it, prints its address on one line, and runs until it is ended (SIGTERM)

    from privbus import PrivateBus
    with PrivateBus(dir) as bus:    bus.address: "unix:path=DIR/bus"
        ...

Its policy lets anyone on it own any name and call anything: the stand-ins own org.bluez, org.ofono and org.bluez.obex
there, as the real daemons do on the system bus. No other process of the machine is on it.
"""
import os
import pathlib
import signal
import shutil
import subprocess
import sys
import tempfile
import time

CONFIG = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path={socket}</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
"""


class PrivateBus:
    def __init__(self, folder):
        self.folder = pathlib.Path(folder)
        self.socket = self.folder / "bus"
        self.short = None
        if len(str(self.socket)) > 100:   # a unix socket's path has 108 bytes (Bazel's test folders are deeper)
            self.short = pathlib.Path(tempfile.mkdtemp(prefix="privbus-", dir="/tmp"))   # not TMPDIR: that is the deep one
            self.socket = self.short / "bus"
        self.address = f"unix:path={self.socket}"
        self.process = None

    def start(self, wait=5.0):
        self.folder.mkdir(parents=True, exist_ok=True)
        self.socket.parent.mkdir(parents=True, exist_ok=True)
        conf = self.folder / "bus.conf"
        conf.write_text(CONFIG.format(socket=self.socket))
        if self.socket.exists():
            self.socket.unlink()
        # --nofork and its own configuration only: no --session or --system, which would read the machine's
        self.process = subprocess.Popen(["dbus-daemon", "--nofork", "--nopidfile", f"--config-file={conf}"],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        end = time.monotonic() + wait
        while time.monotonic() < end:
            if self.socket.exists():
                return self
            if self.process.poll() is not None:
                raise RuntimeError("dbus-daemon ended: " + self.process.stderr.read().decode(errors="replace"))
            time.sleep(0.02)
        self.stop()
        raise RuntimeError(f"no bus at {self.socket} after {wait} s")

    def stop(self):
        if self.process and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(3)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        if self.process:
            self.process.stderr.close()
        self.process = None
        if self.socket.exists():
            self.socket.unlink()
        if self.short:
            shutil.rmtree(self.short, ignore_errors=True)

    def __enter__(self):
        return self.start()

    def __exit__(self, *_):
        self.stop()


if __name__ == "__main__":
    bus = PrivateBus(sys.argv[1]).start()
    print(bus.address, flush=True)
    signal.signal(signal.SIGTERM, lambda *_: (bus.stop(), sys.exit(0)))
    try:
        bus.process.wait()
    except KeyboardInterrupt:
        bus.stop()
