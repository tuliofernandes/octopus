"""Start or reuse the foreground development daemon."""

import fcntl
import os
import pathlib
import pwd
import stat
import subprocess
import sys
import time


LOAD_SECONDS = 120
LOG_RETAIN_BYTES = 1024 * 1024
DIRECTORY_FLAGS = os.O_DIRECTORY | os.O_NOFOLLOW | os.O_CLOEXEC


def open_state_directory():
    home = os.environ.get("HOME") or pwd.getpwuid(os.geteuid()).pw_dir
    state = pathlib.Path(os.environ.get("XDG_STATE_HOME", ""))
    if not state.is_absolute():
        state = pathlib.Path(home) / ".local" / "state"
    if not state.is_absolute() or ".." in state.parts:
        raise ValueError("the development state path must be absolute")
    path = state / "octopus"
    uid = os.geteuid()
    ancestor = pathlib.Path("/")
    fd = os.open(ancestor, DIRECTORY_FLAGS)
    try:
        for component in path.parts[1:]:
            ancestor /= component
            try:
                os.mkdir(component, mode=0o700, dir_fd=fd)
            except FileExistsError:
                pass
            child = os.open(component, DIRECTORY_FLAGS, dir_fd=fd)
            os.close(fd)
            fd = child
            info = os.fstat(fd)
            mode = stat.S_IMODE(info.st_mode)
            sticky_root = info.st_uid == 0 and bool(mode & stat.S_ISVTX)
            # Each step pins an owned directory and refuses symlinks. The
            # private final directory protects the log inside shared groups.
            writable = mode & (0o022 if info.st_uid == 0 else 0o002)
            if info.st_uid not in (0, uid) or (writable and not sticky_root):
                raise ValueError(f"unsafe development state directory: {str(ancestor)!r}")
        if info.st_uid != uid or mode != 0o700:
            raise ValueError(f"development state directory must be owned by you, mode 0700: {path}")
        return path, fd
    except BaseException:
        os.close(fd)
        raise


def open_log(dir_fd):
    flags = os.O_RDWR | os.O_CREAT | os.O_APPEND | os.O_NOFOLLOW | os.O_CLOEXEC | os.O_NONBLOCK
    fd = os.open("octopusd.log", flags, 0o600, dir_fd=dir_fd)
    info = os.fstat(fd)
    if (not stat.S_ISREG(info.st_mode) or stat.S_IMODE(info.st_mode) != 0o600
            or info.st_uid != os.geteuid() or info.st_nlink != 1):
        os.close(fd)
        raise ValueError("development log must be a private regular file")
    return fd


def drain_log(fd):
    remaining = LOG_RETAIN_BYTES - os.fstat(fd).st_size
    with os.fdopen(fd, "wb", buffering=0) as log:
        while data := sys.stdin.buffer.read1(65536):
            if remaining <= 0:
                continue
            entry = memoryview(data)[:remaining]
            while entry:
                try:
                    written = log.write(entry)
                except OSError:
                    remaining = 0
                    break
                remaining -= written
                entry = entry[written:]


def daemon_environment():
    allowed = ("HOME", "XDG_RUNTIME_DIR", "LANG", "LC_ALL", "LC_CTYPE")
    return {**{name: os.environ[name] for name in allowed if name in os.environ},
            "PATH": "/usr/bin:/bin"}


def supervise_configured():
    systemctl = pathlib.Path("/usr/bin/systemctl")
    if not systemctl.is_file():
        return False
    try:
        unit = subprocess.run(
            [systemctl, "--user", "show", "-p", "LoadState", "--value", "octopusd.service"],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
            text=True, timeout=2, check=False,
        )
    except subprocess.TimeoutExpired as error:
        raise ValueError("could not check the systemd user service; inspect octopusd.service") from error
    return unit.returncode == 0 and unit.stdout.strip() not in ("", "not-found")


def status(octo, deadline):
    remaining = deadline - time.monotonic()
    if remaining <= 0:
        raise TimeoutError("daemon readiness timed out")
    result = subprocess.run(
        [octo, "--status"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
        stderr=subprocess.PIPE, text=True, errors="replace", check=False,
        timeout=min(5, remaining),
    )
    return result.returncode, (result.stderr or result.stdout).strip()


def await_daemon(octo, deadline, child=None, log_path=None):
    early_exit = None
    while True:
        code, detail = status(octo, deadline)
        if code == 0:
            return
        if code not in (2, 4) or (code == 4 and child is None):
            raise ValueError(f"daemon unavailable ({detail or code}); inspect it and restart if needed")
        if child is not None and child.poll() is not None and code == 4:
            now = time.monotonic()
            if early_exit is None:
                early_exit = now
            if now - early_exit > 1:
                raise ValueError(f"daemon exited with {child.returncode}; see {log_path}")
        time.sleep(0.1)


def launch(octo, daemon, model, deadline):
    path, dir_fd = open_state_directory()
    try:
        fd = open_log(dir_fd)
    finally:
        os.close(dir_fd)
    try:
        while True:
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except BlockingIOError:
                if time.monotonic() >= deadline:
                    raise TimeoutError("another launcher is still waiting for the daemon")
                time.sleep(0.1)

        code, detail = status(octo, deadline)
        if code == 0:
            return
        if code == 2:
            await_daemon(octo, deadline)
            return
        if code != 4:
            raise ValueError(f"daemon unavailable ({detail or code}); inspect it and restart if needed")
        if supervise_configured():
            raise ValueError("start the configured service with systemctl --user start octopusd")

        os.ftruncate(fd, 0)
        read_fd, write_fd = os.pipe2(os.O_CLOEXEC)
        try:
            subprocess.Popen(
                [sys.executable, __file__, "--drain-log", str(fd)], stdin=read_fd,
                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, pass_fds=(fd,),
                env=daemon_environment(), start_new_session=True,
            )
            child = subprocess.Popen(
                [daemon, "--model-path", model], stdin=subprocess.DEVNULL,
                stdout=write_fd, stderr=write_fd, env=daemon_environment(),
                cwd=daemon.parent.parent, close_fds=True, start_new_session=True,
            )
        finally:
            os.close(read_fd)
            os.close(write_fd)
        await_daemon(octo, deadline, child, path / "octopusd.log")
    finally:
        fcntl.flock(fd, fcntl.LOCK_UN)
        os.close(fd)


def main():
    checkout = pathlib.Path(sys.argv[1])
    args = sys.argv[2:]
    octo = checkout / "build" / "octo"
    daemon = checkout / "build" / "octopusd"
    model = checkout / "models" / "Qwen3.5-9B-Q8_0.gguf"
    check = subprocess.run([octo, "--check-arguments", *args], check=False)
    if check.returncode != 10:
        return check.returncode if check.returncode >= 0 else 128 - check.returncode

    deadline = time.monotonic() + LOAD_SECONDS
    code, detail = status(octo, deadline)
    if code == 4:
        launch(octo, daemon, model, deadline)
    elif code == 2:
        await_daemon(octo, deadline)
    elif code != 0:
        raise ValueError(f"daemon unavailable ({detail or code}); inspect it and restart if needed")
    os.execv(octo, [str(octo), *args])


if __name__ == "__main__":
    try:
        if len(sys.argv) == 3 and sys.argv[1] == "--drain-log":
            drain_log(int(sys.argv[2]))
        else:
            sys.exit(main())
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        sys.exit(f"start.sh: {error}")
    except KeyboardInterrupt:
        sys.exit(130)
