import pathlib
import signal
import socket
import stat
import subprocess
import sys
import unittest

from process_harness import ProcessGroup


DAEMON, CLIENT = map(pathlib.Path, sys.argv[1:])
sys.argv[1:] = []


class EndpointTest(unittest.TestCase):
    def setUp(self):
        self.group = ProcessGroup()
        self.group.__enter__()
        self.addCleanup(self.group.__exit__)
        self.runtime = pathlib.Path(self.group.env["XDG_RUNTIME_DIR"])
        self.socket_path = self.runtime / "octopus.sock"
        self.lock_path = self.runtime / "octopus.lock"
        self.daemon_args = [DAEMON, "--model-path", self.group.root / "missing.gguf"]

    def cli(self, mode):
        return subprocess.run(
            [CLIENT, mode], env=self.group.env, cwd=self.group.root,
            stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=3, check=False,
        )

    def start(self):
        child = self.group.spawn(self.daemon_args)
        self.group.wait_for(child, lambda: self.cli("--ping").returncode == 0)
        return child

    def test_ping_lock_lifetime_and_signals(self):
        self.assertEqual(self.cli("--status").returncode, 4)
        daemon = self.start()
        contender = self.group.spawn(self.daemon_args)
        self.assertNotEqual(contender.wait(timeout=5), 0)
        self.assertEqual(stat.S_IMODE(self.socket_path.stat().st_mode), 0o600)
        self.assertEqual(stat.S_IMODE(self.lock_path.stat().st_mode), 0o600)

        daemon.send_signal(signal.SIGHUP)
        ping = self.cli("--ping")
        self.assertEqual((ping.returncode, ping.stdout), (0, "pong\n"), ping.stderr)
        daemon.send_signal(signal.SIGINT)
        self.assertEqual(daemon.wait(timeout=8), 0)
        self.assertFalse(self.socket_path.exists())
        self.assertTrue(self.lock_path.is_file())

    def test_an_orphan_is_replaced_but_successor_is_preserved(self):
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as orphan:
            orphan.bind(str(self.socket_path))
            self.socket_path.chmod(0o600)
        daemon = self.start()
        self.socket_path.rename(self.runtime / "renamed.sock")
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as successor:
            successor.bind(str(self.socket_path))
            current_inode = self.socket_path.stat().st_ino
            daemon.terminate()
            self.assertEqual(daemon.wait(timeout=8), 0)
            self.assertEqual(self.socket_path.stat().st_ino, current_inode)

    def test_foreign_path_is_preserved(self):
        target = self.runtime / "sentinel"
        target.write_text("untouched")
        self.socket_path.symlink_to(target)
        child = self.group.spawn(self.daemon_args)
        self.assertNotEqual(child.wait(timeout=5), 0)
        self.assertTrue(self.socket_path.is_symlink())
        self.assertEqual(target.read_text(), "untouched")

    def test_client_isolation_on_invalid_partial_frame(self):
        self.start()
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
            client.connect(str(self.socket_path))
            client.sendall(b'{"version":1,')
            client.shutdown(socket.SHUT_WR)
        self.assertEqual(self.cli("--ping").stdout, "pong\n")

    def test_home_fallback(self):
        self.group.env.pop("XDG_RUNTIME_DIR")
        home = pathlib.Path(self.group.env["HOME"])
        daemon = self.start()
        self.assertEqual(stat.S_IMODE((home / ".octopus").stat().st_mode), 0o700)
        self.assertTrue((home / ".octopus" / "octopus.sock").is_socket())
        daemon.terminate()
        self.assertEqual(daemon.wait(timeout=8), 0)
        self.assertFalse((home / ".octopus" / "octopus.sock").exists())


if __name__ == "__main__":
    unittest.main()
