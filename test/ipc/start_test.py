import concurrent.futures
import pathlib
import shutil
import subprocess
import time
import unittest

from process_harness import ProcessGroup


SOURCE = pathlib.Path(__file__).resolve().parents[2]
CLIENT = """#!/usr/bin/env python3
import os, pathlib, sys
runtime = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])
args = sys.argv[1:]
if args[0] == "--check-arguments":
    if args[1] == "--help":
        print("Usage")
        raise SystemExit(0)
    if args[1] == "--bad":
        raise SystemExit(1)
    raise SystemExit(10)
if args[0] == "--status":
    path = runtime / "status"
    raise SystemExit(int(path.read_text()) if path.exists() else 4)
print(os.getcwd())
print(repr(args))
raise SystemExit(7)
"""
DAEMON = """#!/usr/bin/env python3
import fcntl, os, pathlib, sys, time
runtime = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])
with (runtime / "fixture-lock").open("a") as lock:
    try:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except BlockingIOError:
        raise SystemExit(1)
    assert pathlib.Path(sys.argv[2]).is_absolute()
    (runtime / "started").touch(exist_ok=False)
    sys.stderr.write("log fixture\\n" + "A" * (2 * 1024 * 1024))
    sys.stderr.flush()
    (runtime / "status").write_text("2")
    time.sleep(0.15)
    (runtime / "status.new").write_text("0")
    (runtime / "status.new").replace(runtime / "status")
"""


class LauncherTest(unittest.TestCase):
    def setUp(self):
        self.group = ProcessGroup()
        self.group.__enter__()
        self.addCleanup(self.group.__exit__)
        self.runtime = pathlib.Path(self.group.env["XDG_RUNTIME_DIR"])
        self.checkout = self.group.root / "checkout with spaces"
        self.checkout.mkdir()
        (self.checkout / "build").mkdir()
        (self.checkout / "scripts").mkdir()
        self.launcher = self.checkout / "start.sh"
        shutil.copy2(SOURCE / "start.sh", self.launcher)
        shutil.copy2(SOURCE / "scripts/start_octopus.py", self.checkout / "scripts")
        self.group.env["XDG_STATE_HOME"] = str(self.group.root / "state")
        for name, content in (("octo", CLIENT), ("octopusd", DAEMON)):
            executable = self.checkout / "build" / name
            executable.write_text(content)
            executable.chmod(0o700)

    def start(self, *args):
        return subprocess.run(
            [self.launcher, *args], env=self.group.env, cwd=self.group.root,
            text=True, capture_output=True, timeout=8, check=False,
        )

    def test_help_and_parse_error_stay_local(self):
        self.assertEqual(self.start("--help").stdout, "Usage\n")
        self.assertEqual(self.start("--bad").returncode, 1)
        self.assertFalse((self.runtime / "started").exists())

    def test_concurrent_starts_share_daemon_and_preserve_arguments(self):
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            runs = list(pool.map(lambda _: self.start("ask", "two words"), range(2)))
        for run in runs:
            self.assertEqual(run.returncode, 7, run.stderr)
            self.assertEqual(run.stdout.splitlines(), [str(self.group.root), "['ask', 'two words']"])
        self.assertEqual(self.start("ask", "again").returncode, 7)
        log = pathlib.Path(self.group.env["XDG_STATE_HOME"]) / "octopus" / "octopusd.log"
        self.assertEqual(log.stat().st_mode & 0o777, 0o600)
        self.assertEqual(log.stat().st_size, 1024 * 1024)
        self.assertTrue(log.read_text().startswith("log fixture\n"))
        self.assertTrue((self.runtime / "started").exists())

    def test_pending_daemon_is_reused(self):
        pending = self.runtime / "status"
        pending.write_text("2")
        with concurrent.futures.ThreadPoolExecutor(max_workers=1) as pool:
            run = pool.submit(self.start, "ask", "pending")
            time.sleep(0.2)
            self.assertFalse(run.done())
            ready = pending.with_suffix(".new")
            ready.write_text("0")
            ready.replace(pending)
            self.assertEqual(run.result(timeout=3).returncode, 7)
        self.assertFalse((self.runtime / "started").exists())

    def test_account_owned_group_writable_ancestors_keep_state_private(self):
        environments = self.group.root / "environments"
        environment = environments / "octopus-env"
        environment.mkdir(parents=True)
        for directory in (environments, environment):
            directory.chmod(0o775)
        state = environment / ".local" / "state"
        self.group.env["XDG_STATE_HOME"] = str(state)

        run = self.start("ask", "question")
        self.assertEqual(run.returncode, 7, run.stderr)
        directory = state / "octopus"
        self.assertEqual(directory.stat().st_mode & 0o777, 0o700)
        self.assertEqual((directory / "octopusd.log").stat().st_mode & 0o777, 0o600)

    def test_world_writable_ancestor_is_identified(self):
        ancestor = self.group.root / "public"
        ancestor.mkdir()
        ancestor.chmod(0o777)
        self.group.env["XDG_STATE_HOME"] = str(ancestor / "state")

        run = self.start("ask", "question")
        self.assertEqual(run.returncode, 1)
        self.assertIn(f"unsafe development state directory: {str(ancestor)!r}", run.stderr)
        self.assertFalse((self.runtime / "started").exists())

    def test_linked_state_directory_is_rejected(self):
        state = pathlib.Path(self.group.env["XDG_STATE_HOME"])
        target = self.group.root / "state-target"
        target.mkdir(mode=0o700)
        state.symlink_to(target)
        self.assertEqual(self.start("ask", "question").returncode, 1)
        self.assertFalse((self.runtime / "started").exists())
        self.assertEqual(list(target.iterdir()), [])

    def test_ambiguous_or_unavailable_status_does_not_start(self):
        for status in (1, 3):
            with self.subTest(status=status):
                (self.runtime / "status").write_text(str(status))
                self.assertNotEqual(self.start("ask", "question").returncode, 0)
                self.assertFalse((self.runtime / "started").exists())


if __name__ == "__main__":
    unittest.main()
