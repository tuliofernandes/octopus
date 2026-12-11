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

`build.sh` replaces `build/` and builds the `octo` executable and its tool
modules. For an incremental build, use `cmake --build build --target octo`.

## Run

From the repository root, run `./setup.sh` once to download and verify the
default Qwen3.5 9B GGUF and the 4B GGUF used for evaluation. Together they
take about 12.3 GB in `models/`.

```sh
./build/octo
./build/octo ask "Explain what a UNIX pipe does."
```

Chat supports tools and terminal Markdown rendering. Use Ctrl+C to cancel a
response and Ctrl+D to exit. The one-shot `ask` mode prints plain output for
pipes and scripts.

## Test

```sh
cmake --preset ci-ninja-debug -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

See the [evaluation guide](test/eval/README.md) for deterministic chat
fixtures and optional runs with local GGUFs. If `clang-format` is available
at configure time, run `cmake --build build --target format-check`.

[License](LICENSE)
