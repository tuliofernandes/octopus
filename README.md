# Octopus

Octopus is a general-purpose AI assistant tailored to UNIX systems. It runs
the model and conversation locally with llama.cpp and gives you an interactive
terminal chat and a one-shot command for scripts.

- Chat across multiple turns, edit multiline prompts, and read rendered
  Markdown in the terminal.
- Let chat look up information on the web or run shell commands. Octopus asks
  for approval before each shell command.

All inference stays on your machine. The web search tool sends its queries to
an external search service when used. Linux is the verified platform.

## Build from source

You'll need:

- A C++17 toolchain, Git, CMake 3.25 or newer, and Ninja.
- Python 3 with `venv` and `pip` support. The commands below install the pinned
  Conan version into a project-local virtual environment.
- Vulkan loader development files, Vulkan and SPIR-V headers, and `glslc`
  for the default build. GPU inference needs a Vulkan loader and a compatible
  driver at runtime.
- `curl` and `sha256sum` for model setup.

From the repository root:

```sh
git submodule update --init --recursive
python3 -m venv .venv
./.venv/bin/python -m pip install -r requirements-build.txt
./build.sh
```

`build.sh` replaces `build/` and builds `octo`, `octopusd`, and the native
tool modules. For an incremental build, use
`cmake --build build --target octo octopusd`.

```sh
cmake --install build --prefix "$PWD/install"
./install/bin/octo --help
```

The prefix includes both executables, the tool modules, and the bundled
inference libraries. The daemon uses the host C++ and OpenMP runtimes.
Vulkan inference also needs the Vulkan loader and a compatible driver.

## Run

Run `./setup.sh` once from the checkout to download and verify the default
Qwen3.5 9B GGUF and the 4B GGUF used for evaluation. They take about 12.3 GB.

```sh
./start.sh
./start.sh ask "Explain what a UNIX pipe does."
./build/octo --ping
./build/octo --status
```

`start.sh` uses Python 3 to start or reuse the checkout daemon and capture
its logs. The installed executables run independently of the launcher.
The daemon owns the model and conversation sessions. Both executables use a private Unix socket in
`$XDG_RUNTIME_DIR` or `$HOME/.octopus`. Use the same runtime directory in
the environments of the daemon and its clients.

The development launcher records the daemon's output in
`${XDG_STATE_HOME:-$HOME/.local/state}/octopus/octopusd.log`, mode `0600`,
in an owner-only directory with mode `0700`. Account-owned ancestors
may allow group writes. Each start replaces the previous log and retains
the first 1 MiB of output.
To stop a launcher
instance, verify its PID and executable in the process list and send that PID
`SIGTERM`. Restart after changing the model or rebuilding the daemon.

To run an installed daemon in the foreground, use an absolute path to the
GGUF in the service configuration or on the command line.

```sh
./install/bin/octopusd --model-path /absolute/path/to/Qwen3.5-9B-Q8_0.gguf
```

For Linux with a systemd user manager, adapt the executable and model paths
in `contrib/systemd/octopusd.service`, copy it into
`~/.config/systemd/user/`. Reload the user manager and enable the service.

```sh
systemctl --user daemon-reload
systemctl --user enable --now octopusd.service
journalctl --user -u octopusd.service
```

`octo --ping` checks the connection. `octo --status` returns JSON and
exits with 0 when ready, 2 while loading, 3 when unavailable, 4 when absent,
or 1 on connection or protocol errors.

Chat renders Markdown and requires interactive approval before running shell
commands. Use Ctrl+C to cancel a response and Ctrl+D to exit. `octo ask` prints
plain output for pipes and scripts.

## Test

```sh
cmake --preset ci-ninja-debug -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

See the [evaluation guide](test/eval/README.md) for deterministic chat
fixtures and optional runs with local GGUFs. If `clang-format` is available
at configure time, run `cmake --build build --target format-check`.

### Optional probes

```sh
cmake --build build --target check-optional-probes
./build/test/octopus_model_template_probe models/Qwen3.5-4B-Q4_K_M.gguf tools
./build/test/octopus_tool_call_probe models/Qwen3.5-4B-Q4_K_M.gguf build/share/octopus/tools
```

The tool call probe reads the selected manifest and uses an in-memory handler.
Its default mode checks two greeting turns and a plain reply. Pass `os.exec`
for a fixed stdout fixture, `uptime` for a fixed uptime fixture, or
`permission-allow` / `permission-deny` to check the approval path with the
same stdout fixture. Each tool turn authorizes a single call with exact
arguments. The permission modes check execution counts in memory.

[License](LICENSE)
