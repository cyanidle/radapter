#!/usr/bin/env python3
"""Mosquitto broker for tests/mqtt.lua.

Runs the system mosquitto daemon on 127.0.0.1:<port> with a generated
config: anonymous clients allowed, a password file that only knows the user
"ok" (so a client presenting another name is refused), no persistence.
Prints READY once the listener accepts connections; SIGTERM (the Process
worker's Terminate/Destroy) stops mosquitto too.

The binary is copied next to the generated config: Ubuntu 26.04 confines
/usr/sbin/mosquitto with an AppArmor profile that only lets it read
/etc/mosquitto/*, so the system binary cannot open a config in a temp dir.
"""
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time

MOSQUITTO = shutil.which("mosquitto") or "/usr/sbin/mosquitto"
MOSQUITTO_PASSWD = shutil.which("mosquitto_passwd") or "/usr/bin/mosquitto_passwd"


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 18830
    if not os.access(MOSQUITTO, os.X_OK):
        print("mosquitto is not installed", file=sys.stderr, flush=True)
        sys.exit(2)

    tmp = tempfile.mkdtemp(prefix="radapter-mqtt-")
    try:
        pwfile = os.path.join(tmp, "passwd")
        subprocess.run([MOSQUITTO_PASSWD, "-c", "-b", pwfile, "ok", "secret"], check=True)
        conf = os.path.join(tmp, "mosquitto.conf")
        with open(conf, "w", encoding="utf-8") as f:
            f.write(
                f"listener {port} 127.0.0.1\n"
                "allow_anonymous true\n"
                f"password_file {pwfile}\n"
                "persistence false\n"
                "log_dest none\n"
            )
        binary = os.path.join(tmp, "mosquitto")
        shutil.copy2(MOSQUITTO, binary)

        proc = subprocess.Popen([binary, "-c", conf], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def stop(signum, frame):
            del signum, frame
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
            sys.exit(0)

        signal.signal(signal.SIGTERM, stop)
        signal.signal(signal.SIGINT, stop)

        deadline = time.time() + 5
        while time.time() < deadline:
            try:
                with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                    break
            except OSError:
                time.sleep(0.02)
        else:
            proc.kill()
            print("mosquitto did not open the listener", file=sys.stderr, flush=True)
            sys.exit(3)

        print("READY", port, flush=True)
        proc.wait()
        sys.exit(proc.returncode or 0)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
