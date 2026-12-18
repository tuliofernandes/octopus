"""Run IPC fixtures with private addresses, bounded waits, and owned children."""

import os
import pathlib
import subprocess
import tempfile
import time


class ProcessGroup:
    def __enter__(self):
        self._temp = tempfile.TemporaryDirectory(prefix="octopus-ipc-", dir="/var/tmp")
        self.root = pathlib.Path(self._temp.name)
        home, runtime = self.root / "home", self.root / "runtime"
        for path in (home, runtime):
            path.mkdir(mode=0o700)
        self.env = {**os.environ, "HOME": str(home), "XDG_RUNTIME_DIR": str(runtime)}
        self.children = {}
        return self

    def __exit__(self, *_):
        try:
            for child in reversed(self.children):
                if child.poll() is None:
                    child.terminate()
                try:
                    child.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    child.kill()
                    child.wait(timeout=5)
        finally:
            self._temp.cleanup()

    def spawn(self, args, *, cwd=None, env=None):
        prefix = self.root / str(len(self.children))
        stdout, stderr = prefix.with_suffix(".stdout"), prefix.with_suffix(".stderr")
        with stdout.open("wb") as out, stderr.open("wb") as err:
            child = subprocess.Popen(
                args, cwd=cwd or self.root, env=self.env if env is None else env,
                stdin=subprocess.DEVNULL, stdout=out, stderr=err,
                close_fds=True, start_new_session=True,
            )
        self.children[child] = (stdout, stderr)
        return child

    def output(self, child, limit=16384):
        output = []
        for path in self.children[child]:
            with path.open("rb") as stream:
                stream.seek(max(0, path.stat().st_size - limit))
                output.append(stream.read(limit).decode(errors="replace"))
        return tuple(output)

    def wait_for(self, child, condition, *, timeout=5):
        deadline = time.monotonic() + timeout
        while True:
            status = child.poll()
            if status is not None:
                raise RuntimeError(f"child exited with {status}: {self.output(child)[1]}")
            if condition():
                return
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(f"child condition timed out: {self.output(child)[1]}")
            time.sleep(min(0.02, remaining))
