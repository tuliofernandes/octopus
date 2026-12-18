"""Check installed client and foreground daemon under a private endpoint."""

import pathlib
import shutil
import stat
import subprocess
import sys

from process_harness import ProcessGroup


def verify(config):
    cmake, build, config_name, module_suffix, fixture = config
    with ProcessGroup() as group:
        prefix = group.root / "installed prefix"
        subprocess.run(
            [cmake, "--install", build, "--config", config_name, "--prefix", prefix],
            check=True, stdout=subprocess.PIPE, text=True, timeout=30,
        )
        for tool in ("misc/hello_world", "os/exec", "web/search"):
            resource = prefix / "share" / "octopus" / "tools" / tool
            assert (resource / "manifest.json").is_file(), resource
            assert (resource / f"tool{module_suffix}").is_file(), resource

        env = dict(group.env)
        for name in ("LD_LIBRARY_PATH", "LD_PRELOAD", "DYLD_LIBRARY_PATH"):
            env.pop(name, None)
        env["XDG_RUNTIME_DIR"] = str(group.root / "runtime")
        daemon = prefix / "bin" / "octopusd"
        src_octo = prefix / "bin" / "octo"
        octo = group.root / "isolated-octo"
        shutil.copy2(src_octo, octo)

        def cli(*args):
            return subprocess.run(
                [octo, *args], cwd=group.root, env=env, stdin=subprocess.DEVNULL,
                capture_output=True, text=True, timeout=5, check=False,
            )

        help_run = cli("--help")
        assert help_run.returncode == 0 and "Usage" in help_run.stdout, help_run
        status = cli("--status")
        assert status.returncode == 4, status
        child = group.spawn([daemon, "--model-path", group.root / "missing.gguf"], env=env)
        group.wait_for(child, lambda: cli("--status").returncode == 3, timeout=20)
        ping = cli("--ping")
        assert ping.returncode == 0 and ping.stdout == "pong\n", ping
        socket = pathlib.Path(env["XDG_RUNTIME_DIR"]) / "octopus.sock"
        assert stat.S_IMODE(socket.stat().st_mode) == 0o600
        ask = cli("ask", "install smoke")
        assert ask.returncode == 1 and not ask.stdout and ask.stderr, ask
        child.terminate()
        assert child.wait(timeout=10) == 0, group.output(child)
        assert not socket.exists(), socket

        child = group.spawn([fixture, prefix / "share" / "octopus" / "tools"], env=env)
        group.wait_for(child, lambda: cli("--status").returncode == 0)
        assert cli("--ping").stdout == "pong\n"
        answer = cli("ask", "standalone client")
        assert answer.returncode == 0 and answer.stdout == "standalone client\n", answer


if __name__ == "__main__":
    verify(sys.argv[1:])
