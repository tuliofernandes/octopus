"""Exercise the production IPC service and CLI with deterministic, test-only inference."""
import errno
import json
import os
import pathlib
import pty
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import termios
import time

fixture, octo, resources, stateful_resources = (os.path.abspath(path) for path in sys.argv[1:])


def run(*args, environment=None, **kwargs):
    return subprocess.run([octo, *args], env=env if environment is None else environment,
                          cwd=cwd, capture_output=True,
                          timeout=6, **kwargs)


class Connection:
    def __init__(self, environment=None):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(6)
        endpoint = (env if environment is None else environment)["XDG_RUNTIME_DIR"]
        self.socket.connect(str(pathlib.Path(endpoint) / "octopus.sock"))
        self.stream = self.socket.makefile("rb")
        self.number = 0

    def send(self, kind, *, request=None, **payload):
        if request is None:
            self.number += 1
            request = self.number
        self.socket.sendall(json.dumps(dict(version=1, type=kind, request_id=request,
                                           payload=payload)).encode() + b"\n")
        return request

    def receive(self):
        return json.loads(self.stream.readline())

    def request(self, kind, **payload):
        request = self.send(kind, **payload)
        result = self.receive()
        assert result["request_id"] == request, result
        return result

    def close(self):
        self.stream.close()
        self.socket.close()


def wait_ready(daemon, environment=None):
    deadline = time.monotonic() + 5
    while (status := run("--status", environment=environment)).returncode != 0:
        assert daemon.poll() is None and time.monotonic() < deadline, status.stderr
        time.sleep(0.04)
    return json.loads(status.stdout)["epoch"]


def until(client, *kinds):
    while (event := client.receive())["type"] not in kinds:
        pass
    return event


def wait_for_text(fd, expected):
    received = b""
    deadline = time.monotonic() + 8
    while expected not in received:
        left = deadline - time.monotonic()
        assert left > 0 and select.select([fd], [], [], left)[0], received
        try:
            received += os.read(fd, 4096)
        except OSError as exc:
            if exc.errno == errno.EIO:
                raise AssertionError(received) from exc
            raise
    return received


with tempfile.TemporaryDirectory(prefix="octopus-remote-", dir="/var/tmp") as tmp:
    base = pathlib.Path(tmp)
    cwd = base / "work with spaces"
    cwd.mkdir()
    env = dict(os.environ, XDG_RUNTIME_DIR=str(base), HOME=str(base), TERM="xterm")
    daemon = subprocess.Popen([fixture, resources], cwd=base, env=env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        epoch = wait_ready(daemon)
        assert run("--ping").stdout == b"pong\n"
        assert run("ask", "one question").stdout == b"one question\n"
        assert run("ask", "long").stdout == b"x" * 110000 + b"\n"

        first, second = Connection(), Connection()
        try:
            for client in first, second:
                assert client.request("open_chat", cwd=str(cwd), profile="qwen35",
                                      epoch=epoch)["type"] == "completed"
            assert first.request("turn", text="first answer", epoch=epoch)["payload"]["text"] == "first answer"
            assert first.request("turn", text="history", epoch=epoch)["payload"]["text"] == "history present"
            assert second.request("turn", text="history", epoch=epoch)["payload"]["text"] == "history absent"
            oversize = first.request("turn", text="oversize", epoch=epoch)
            assert oversize["payload"]["code"] == "response_limit", oversize
            assert first.request("turn", text="oversize remembered", epoch=epoch)["payload"]["text"] == "oversize absent"
            slow = first.send("turn", text="slow", epoch=epoch)
            time.sleep(0.08)
            assert second.request("turn", text="history", epoch=epoch)["payload"]["code"] == "busy"
            assert run("--ping").stdout == b"pong\n"
            third = subprocess.Popen([octo], env=env, cwd=cwd, stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                time.sleep(0.15)
                assert third.poll() is None, third.communicate()
                first.send("cancel", request=slow)
                assert first.receive()["type"] == "cancelled"
                out, err = third.communicate(b"third client\n", timeout=6)
                assert third.returncode == 0 and b"third client" in out, (out, err)
            finally:
                if third.poll() is None:
                    third.kill()
                    third.wait(timeout=5)
            assert first.request("turn", text="lose worker", epoch=epoch)["payload"]["code"] == "backend_restarted"
            epoch = wait_ready(daemon)
            assert first.request("turn", text="history", epoch=epoch)["payload"]["text"] == "history present"
        finally:
            first.close()
            second.close()

        effect = base / "accepted-effect"
        effect.mkdir()
        client = Connection()
        try:
            assert client.request("open_chat", cwd=str(effect), profile="qwen35",
                                  epoch=epoch)["type"] == "completed"
            request = client.send("turn", text="command oversize", epoch=epoch)
            approval = until(client, "approval_required")["payload"]
            client.send("approval_reply", request=request, allow=True,
                        challenge=approval["challenge"], call_id=approval["call_id"])
            assert until(client, "error")["payload"]["code"] == "response_limit"
            assert (effect / "marker").read_text() == "marker"
            assert client.request("turn", text="oversize remembered", epoch=epoch)["payload"]["text"] == "oversize absent"
            assert client.request("turn", text="tool remembered", epoch=epoch)["payload"]["text"] == "tool remembered"
        finally:
            client.close()

        denied = run(input=b"command\nyes\n")
        assert denied.returncode == 0 and not (cwd / "marker").exists(), denied
        assert b"yes" in denied.stdout, denied

        swap = base / "swap session"
        swap.mkdir()
        renamed = base / "previous session"
        owner, intruder = Connection(), Connection()
        try:
            assert owner.request("open_chat", cwd=str(swap), profile="qwen35",
                                 epoch=epoch)["type"] == "completed"
            request = owner.send("turn", text="command", epoch=epoch)
            approval = until(owner, "approval_required")["payload"]
            decision = dict(allow=True, challenge=approval["challenge"],
                            call_id=approval["call_id"])
            intruder.send("approval_reply", request=request, **decision)
            assert intruder.receive()["payload"]["code"] == "invalid_approval"
            swap.rename(renamed)
            swap.mkdir()
            owner.send("approval_reply", request=request, **decision)
            assert until(owner, "error")["payload"]["code"] == "denied"
            assert not (swap / "marker").exists() and not (renamed / "marker").exists()
            assert owner.request("turn", text="after denial", epoch=epoch)["payload"]["text"] == "after denial"
        finally:
            owner.close()
            intruder.close()

        master, slave = pty.openpty()
        tty = subprocess.Popen([octo], stdin=slave, stdout=slave, stderr=slave,
                                env=env, cwd=cwd, start_new_session=True)
        os.close(slave)
        try:
            wait_for_text(master, b" ")
            os.write(master, b"command\r")
            preview = wait_for_text(master, b"[y/N]:")
            assert b"printf marker > marker" in preview and b"work with spaces" in preview, preview
            assert not (cwd / "marker").exists()
            os.write(master, b"yes\n")
            wait_for_text(master, b"tool completed")
            assert (cwd / "marker").read_text() == "marker"
            os.write(master, b"\x04")
            assert tty.wait(timeout=5) == 0
        finally:
            if tty.poll() is None:
                tty.terminate()
            tty.wait(timeout=5)
            os.close(master)
        abandoned = Connection()
        try:
            assert abandoned.request("open_chat", cwd=str(swap), profile="qwen35",
                                     epoch=epoch)["type"] == "completed"
            abandoned.send("turn", text="command", epoch=epoch)
            until(abandoned, "approval_required")
            daemon.terminate()
            assert daemon.wait(timeout=5) == 0
            assert not (swap / "marker").exists()
        finally:
            abandoned.close()
    finally:
        daemon.terminate()
        out, err = daemon.communicate(timeout=6)
        assert daemon.returncode == 0, (out, err)
        for private in (b"private backend diagnostic", b"command", b"one question", b"marker"):
            assert private not in out + err, (out, err)

    locked_output = base / "flow-controlled"
    locked_output.mkdir(mode=0o700)
    alternate = dict(env, XDG_RUNTIME_DIR=str(locked_output))
    master, slave = pty.openpty()
    termios.tcflow(slave, termios.TCOOFF)
    daemon = subprocess.Popen([fixture, resources], env=alternate, stdout=slave, stderr=slave)
    try:
        wait_ready(daemon, alternate)
        assert run("--ping", environment=alternate).stdout == b"pong\n"
        daemon.terminate()
        assert daemon.wait(timeout=5) == 0
    finally:
        if daemon.poll() is None:
            daemon.kill()
            daemon.wait(timeout=5)
        os.close(master)
        os.close(slave)

    runtime = base / "untrusted-catalog-runtime"
    runtime.mkdir(mode=0o700)
    alternate = dict(env, XDG_RUNTIME_DIR=str(runtime))
    prefix = base / "nested" / "unsafe-prefix"
    catalog = prefix / "share" / "octopus" / "tools"
    shutil.copytree(resources, catalog)
    module = next((catalog / "os" / "exec").glob("tool.*"))

    def assert_catalog_refused(path):
        daemon = subprocess.Popen([fixture, str(path)], env=alternate,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            epoch = wait_ready(daemon, alternate)
            client = Connection(alternate)
            try:
                response = client.request("open_chat", profile="qwen35", epoch=epoch, cwd=str(cwd))
                assert response["payload"].get("code") == "catalog_unavailable", response
                assert client.request("status")["payload"]["chat_available"] is False
                assert run("ask", "ask still available", environment=alternate).stdout == b"ask still available\n"
            finally:
                client.close()
        finally:
            daemon.terminate()
            daemon.communicate(timeout=6)
            assert daemon.returncode == 0

    module.chmod(0o766)
    assert_catalog_refused(catalog)
    module.chmod(0o755)
    prefix.chmod(0o775)
    assert_catalog_refused(catalog)
    prefix.chmod(0o755)
    alias = base / "alias"
    alias.symlink_to(prefix.parent, target_is_directory=True)
    assert_catalog_refused(alias / prefix.name / "share" / "octopus" / "tools")

    clock = base / "resume-clock"
    def set_clock(value):
        new = base / "sample"
        new.write_text(value)
        new.replace(clock)

    def assert_approval_invalidated(baseline, current, should_recover):
        set_clock(baseline)
        clock_env = dict(alternate, OCTOPUS_FIXTURE_RESUME_CLOCK=str(clock))
        daemon = subprocess.Popen([fixture, resources], env=clock_env,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        approval_dir = base / "approval-directory"
        approval_dir.mkdir(exist_ok=True)
        client = None
        try:
            epoch = wait_ready(daemon, clock_env)
            client = Connection(clock_env)
            assert client.request("open_chat", cwd=str(approval_dir), profile="qwen35",
                                  epoch=epoch)["type"] == "completed"
            request = client.send("turn", text="command", epoch=epoch)
            approval = until(client, "approval_required")["payload"]
            set_clock(current)
            client.send("approval_reply", request=request, allow=True,
                        challenge=approval["challenge"], call_id=approval["call_id"])
            terminal = until(client, "error", "cancelled", "completed")
            assert terminal["type"] != "completed", terminal
            assert not (approval_dir / "marker").exists()
            if should_recover:
                assert wait_ready(daemon, clock_env) > epoch
            else:
                set_clock(baseline)
                assert wait_ready(daemon, clock_env) == epoch
        finally:
            if client is not None:
                client.close()
            daemon.terminate()
            daemon.communicate(timeout=6)
            assert daemon.returncode == 0

    assert_approval_invalidated("0", "unobservable", False)
    assert_approval_invalidated("0", "3000", True)

    set_clock("unobservable")
    clock_env = dict(alternate, OCTOPUS_FIXTURE_RESUME_CLOCK=str(clock))
    daemon = subprocess.Popen([fixture, resources], env=clock_env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        epoch = wait_ready(daemon, clock_env)
        client = Connection(clock_env)
        approval_dir = base / "approval-directory"
        try:
            assert client.request("open_chat", cwd=str(approval_dir), profile="qwen35",
                                  epoch=epoch)["type"] == "completed"
            refused = client.request("turn", text="command", epoch=epoch)
            assert refused["type"] == "cancelled", refused
            assert not (approval_dir / "marker").exists()
            set_clock("1000")
            request = client.send("turn", text="command", epoch=epoch)
            approval = until(client, "approval_required")["payload"]
            client.send("approval_reply", request=request, allow=True,
                        challenge=approval["challenge"], call_id=approval["call_id"])
            assert until(client, "completed")["payload"]["text"] == "tool completed"
            assert (approval_dir / "marker").read_text() == "marker"
        finally:
            client.close()
    finally:
        daemon.terminate()
        daemon.communicate(timeout=6)
        assert daemon.returncode == 0

    slow_catalog = base / "slow-destruction" / "share" / "octopus" / "tools"
    shutil.copytree(stateful_resources, slow_catalog)
    for directory in (slow_catalog.parent, slow_catalog.parent.parent,
                      slow_catalog.parent.parent.parent):
        directory.chmod(0o755)
    (slow_catalog / "test" / "stateful" / "manifest.json").chmod(0o644)
    log = base / "lifetime-log"
    release = base / "release-destruction"
    lifetime_env = dict(alternate, OCTOPUS_STATEFUL_FIXTURE_LOG=str(log),
                        OCTOPUS_STATEFUL_FIXTURE_DESTROY_GATE=str(release))
    daemon = subprocess.Popen([fixture, str(slow_catalog)], env=lifetime_env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        epoch = wait_ready(daemon, lifetime_env)
        client = Connection(lifetime_env)
        try:
            opened = client.request("open_chat", cwd=str(cwd), profile="qwen35", epoch=epoch)
            assert opened["type"] == "completed", opened
        finally:
            client.close()
        deadline = time.monotonic() + 3
        while "destroy" not in log.read_text().splitlines():
            assert time.monotonic() < deadline
            time.sleep(0.005)
        ping = subprocess.run([octo, "--ping"], env=lifetime_env, cwd=cwd,
                              capture_output=True, timeout=1)
        assert ping.stdout == b"pong\n", ping
        assert "destroyed" not in log.read_text().splitlines()
    finally:
        release.touch()
        daemon.terminate()
        daemon.communicate(timeout=6)
        assert daemon.returncode == 0
    assert "destroyed" in log.read_text().splitlines()
