# Octopus

Octopus is a local-first conversational AI agent for UNIX/Linux, written in
C++17 and powered by llama.cpp. The current product is a terminal CLI named
`octo` with one-shot and multi-turn conversation modes.

Current capabilities include:

- completed-turn Markdown rendering in interactive terminals, while backend
  generation remains streamed internally;
- a multi-turn conversation loop;
- one-shot `ask` mode;
- `> ` interactive prompts and multiline editing with UTF-8 code-point cursor
  and deletion behavior, terminal-width-aware redraw, paste, Ctrl+C
  cancellation, and Ctrl+D exit;
- a model-neutral runtime contract for prompt compilation, capabilities,
  inference, and assistant-response parsing;
- an Alibaba Qwen3.5 integration that uses the GGUF's embedded Jinja
  template with thinking disabled;
- typed `--model qwen35` selection while loading one model per process;
- testable runtime, model-integration, inference, and CLI boundaries that do
  not require a model in unit tests.

Persistence, runtime backend selection, configuration loading, and a daemon
are not implemented yet.

## Prerequisites

Octopus requires Python 3 with virtual-environment support, CMake 3.25 or
newer, Ninja, Git, and a C++17 toolchain. `clang-format` is optional and only
needed for the `format-check` target.

Install them on a current release of your distribution with one of these
commands:

### Debian and Ubuntu

```bash
sudo apt update
sudo apt install build-essential cmake ninja-build git python3 python3-venv clang-format
```

Ubuntu 22.04 ships a CMake version older than 3.25. Use a newer Ubuntu release
or install a current CMake separately.

### Fedora

```bash
sudo dnf install gcc gcc-c++ cmake ninja-build git python3 clang-tools-extra
```

### Arch Linux

```bash
sudo pacman -S --needed base-devel cmake ninja git python clang
```

### openSUSE

```bash
sudo zypper install gcc gcc-c++ cmake ninja git python3 python3-pip clang-tools
```

### Vulkan build and runtime

All presets build Vulkan as the sole inference accelerator, with CPU support
for host operations and fallback. Building requires Vulkan development headers,
SPIR-V headers and `glslc` (shaderc), in addition to the prerequisites above.
On Debian/Ubuntu, install `libvulkan-dev spirv-headers glslc`; on Fedora, install
`vulkan-loader-devel vulkan-headers spirv-headers glslc`. Use the equivalent
Vulkan SDK packages on other platforms.

The pinned llama.cpp compiles shaders to embedded SPIR-V during the build.
Running Octopus needs the Vulkan Loader (`libvulkan1` on Debian/Ubuntu,
`vulkan-loader` on Fedora) and an appropriate Vulkan driver, such as Mesa RADV
for AMD. Shader compilers and development headers are build dependencies only.
Other C++ and application dependencies still apply. Linux is the verified
platform; BSD/macOS build and hardware validation remain open.

Use a fresh build directory when migrating from the previous backend; the
removed HIP preset and ROCm compiler environment variables are no longer used.
Other acceleration backends are rejected at configure time. For model-free
CPU-only development builds, explicitly configure with `-DGGML_VULKAN=OFF`.

The setup below installs the pinned Conan 2 release in a project-local
`.venv`. Catch2 3.7.1, nlohmann_json 3.11.3, and the MIT-licensed MD4C 0.5.2 parser are then resolved
through Conan; only MD4C's parser library is used. llama.cpp is fetched by CMake
at the revision pinned in `CMakeLists.txt`.

## Models

Qwen3.5 is the default model, verified on the local AMD Vulkan configuration
(RX 7800 XT via Mesa RADV).
CPU short requests are operational; the CPU long-context promotion gate exceeded
its time limit. See the [Qwen3.5 notes](src/models/alibaba/qwen3_5/README.md)
for template, capability, and verification details.

Download the exact approved Qwen3.5 artifact with:

```bash
hf download unsloth/Qwen3.5-4B-GGUF Qwen3.5-4B-Q4_K_M.gguf \
  --revision 720bb031aae5488eae5d6a78768e6d826662b2ae \
  --local-dir ./models
echo "00fe7986ff5f6b463e62455821146049db6f9313603938a70800d1fb69ef11a4  models/Qwen3.5-4B-Q4_K_M.gguf" \
  | sha256sum -c -
```

The file is 2,740,937,888 bytes. Its base model license is Apache-2.0. Model
weights remain separately licensed local artifacts and are ignored by Git; do
not package or commit them.

In historical HIP verification on this host, Qwen's short requests used about 2.9 GiB peak RSS and
about 3.0 GiB additional RX 7800 XT VRAM; CPU fallback used about 4.0 GiB peak
RSS and was much slower. Leave headroom beyond these measurements. No projector
is needed for this text-only phase.

## Build

```bash
git submodule update --init --recursive
python3 -m venv .venv
./.venv/bin/python -m pip install -r requirements-build.txt
cmake --preset=ci-ninja-debug
cmake --build ./build
```

Build only the executable with:

```bash
cmake --build ./build --target octo
```

## Run

Start an interactive conversation:

```bash
./build/octo
./build/octo --model qwen35
```

Interactive input uses a `> ` prompt (`... ` on continuation rows). During
generation, Octopus shows an animated transient spinner and removes it before
writing the complete parsed assistant response once. The dormant thinking and
elapsed-time presentation path is retained for future structured thinking but
is not displayed today. Raw generation chunks are not displayed. Exactly one
blank row separates user input and assistant output in both directions.

When terminal color discovery succeeds, each assistant response receives a
subtly contrasting full-width background derived from the terminal's own
background: dark themes become slightly lighter and light themes become
slightly darker. Octopus queries the terminal with OSC 11 and uses `COLORFGBG`
when available; it emits truecolor when `COLORTERM` advertises it and otherwise
chooses a distinct nearby 256-color value. Unsupported terminals simply omit
the response background rather than assuming a fixed color. The final response
supports headings, emphasis/strong text, lists and task items, inline and
fenced code, links, block quotes, line breaks, autolinks, and strikethrough.
Thematic breaks are drawn as horizontal lines, bounded by terminal width.
Block quotes use vertical bars on each line, including wrapped lines; terminals
without UTF-8 use ASCII bars. Other content uses native
terminal wrapping; there is no response gutter, manual response wrapping,
alternate screen, cursor hiding, or OSC hyperlink. Tables are aligned when they
fit the terminal; wider tables retain their rows and use native wrapping. A
table exceeding 16,384 cells falls back to sanitized raw Markdown. Links are
underlined, and named HTML entities are decoded. Raw HTML remains visible
literal text. The entity table can be verified with
`python3 scripts/generate_named_entities.py --check`; the generator documents
the source and Python version. Cancellation clears the
spinner and does not publish a partial answer.

Enhanced rendering requires TTY stdin and stdout, a non-empty `TERM` other than
`dumb`, and a usable terminal width for transient activity. `TERM=dumb` keeps
the TTY prompt and blank-row transcript spacing but omits activity and ANSI
styling. Pipes and redirects receive sanitized raw Markdown with no prompts,
activity, ANSI styling, or renderer-created line wrapping. A non-empty
`NO_COLOR` removes semantic and response-background color only; cursor updates
and semantic bold/italic/strikethrough remain available. An empty `NO_COLOR`
value does not disable color. Invalid UTF-8, model-provided terminal control
bytes, and delayed terminal color-query replies are filtered before output or
input submission.

Precomposed accented input is supported for insertion, cursor movement, and
deletion. Full grapheme-cluster editing for combining sequences and emoji is a
later capability. Terminal resize while an input/status line is already live
is best-effort; width is queried again for later redraws and status updates.

Run a one-shot request:

```bash
./build/octo ask "Who was John Kennedy?"
./build/octo --model qwen35 ask "Who was John Kennedy?"
```

One-shot `ask` always prints sanitized raw assistant text rather than terminal
Markdown styling, including when stdout is a TTY. This keeps it suitable for
pipes and command substitution.

`--model` must precede the mode. It selects one supported family; it does not
accept a filesystem path. Model paths, generation budget, GPU layers,
quantization, and sampling knobs remain internal while the configuration
design is developed.

## Test

```bash
cmake --build ./build --target octopus_tests
ctest -C Debug --test-dir build --output-on-failure
```

If `clang-format` is installed when CMake configures the project:

```bash
cmake --build ./build --target format-check
```

The optional `local-amd-vulkan-debug` development preset is available in
`CMakePresets.json`. It is a build-time configuration, not a user-facing
runtime backend selector.

## Web search

Interactive chat includes automatic `web.search` through SearXNG, using GET and
`format=json`. The legacy default **https://search.lumy.live/search** is not
currently qualified: live checks on 2026-12-07 found no usable instance among
25 tested candidates. An operator may configure a pool of independently
qualified origins. No API key, dynamic discovery, automatic retry or same-request
fallback is used. Inference remains local;
queries and filters go to the public instance operator and its upstream engines.
Public availability, JSON access, supported filters and automation limits depend
on that operator. Search can be rejected or rate limited; it has no SLA.

The native module passed HTTPS fixture, contract and installation checks. During
2026-12-06 validation, the public endpoint rejected the general request and rate
limited the news request. **Live acceptance remains pending**; historical JSON
captures replayed successfully through the module, but do not establish current
availability. Failed requests are reported without bypassing protection.

The trusted tool declares `network.search` and runs without per-call approval,
including without a TTY. `os.exec` retains its per-call shell approval. The model
is instructed to search for recent/changeable or unsupported specific facts,
use local tools for machine state, and respect requests not to search. This is
model guidance, not a guaranteed offline mode. `ask` still has no tools. Qwen
can omit citations or overstate excerpts; evaluation records those limits. After
terminal web service failure the current turn finishes with a deterministic
explanation; later web and shell calls in that batch are blocked. This also blocks
an unrelated shell action proposed after the failure in the same turn; a later
turn uses normal approval and tool policy. Native modules are
trusted in-process code, not isolated extensions. Debug records queries/results.

Arguments are provider-neutral: required UTF-8 `query` (1–600 characters, at most
2400 bytes, no controls or whitespace-only text), optional `max_results`
(1–10/default 5), `category` (`general`/`news`, default `general`), ISO 639-1
`language`, ISO 3166-1 alpha-2 `country`, and `time_range`
(`hour`/`day`/`week`/`month`/`year`). This adapter sends categories and language
(`all` when absent), fixes one page, and applies max_results locally.
`country`, `hour` and `week` return `web.search.unsupported_filter` before HTTP;
they are never silently approximated. Day/month/year depend on upstream support.
The general schema does not promise every integration supports every filter.

Results expose an engine-provided identity, title, URL, bounded plain excerpts,
nullable publication/update dates, actual UTC retrieval time, `recency_basis`,
`partial` and `truncated`. For SearXNG, recency basis is `upstream` when requested,
otherwise `none`; it does not guarantee publication or event recency. Missing or
unrecognized publication dates stay null; human phrases such as “33 minutes ago”
are never converted into invented timestamps. Updates remain null. `partial`
means upstream failures; `truncated` means local clipping. No matches plus upstream
failures is `provider_unavailable`, while an empty healthy response is success.
Neither absence of matches nor partial coverage proves an event did not happen.

The host clock and search budget remain per-turn: two proposals, including
invalid/failed/duplicate proposals, within eight general tool rounds. Duplicate
keys include defaulted category; errors preserve prior call IDs. Search leaves
the next catalog on exhaustion and resets next turn. History is not compacted.
Output is at most 16 KiB; decompressed HTTP bodies 256 KiB. HTTPS CA/hostname
verification, 5 s connection/20 s operation deadlines, cooperative cancellation
and disabled redirects are retained. libcurl is private to the module.

`OCTOPUS_SEARXNG_URLS` configures up to 20 comma-separated endpoints, overriding
`OCTOPUS_SEARXNG_URL` (the legacy single endpoint override). Each must be absolute
HTTPS, without credentials, query or fragment, and end in `/search`. The host
operator is responsible for qualification and recognizing shared operators or
quotas; distinct hosts do not prove independent limits. Same-origin aliases share
one slot. `OCTOPUS_SEARXNG_CA_BUNDLE` selects a trusted CA bundle. These settings
are host configuration, never model arguments, and never disable TLS validation.
Loopback is used only for controlled fixtures.

The pool chooses one eligible origin before each independent request and never
retries that request on another origin. A 429 or transient failure causes a local
per-origin cooldown. `OCTOPUS_SEARXNG_COOLDOWN_SECONDS` sets the initial local
fallback (1–3600, default 60); repeated failures increase it up to 3600 seconds.
A longer valid server `Retry-After` is honored, including HTTP-date, without
shortening it to that cap. 401, rejection/challenge and invalid JSON suspend an
origin for the registry lifetime. If none is eligible, no HTTP is sent. State is
owned by each loaded tool registry and is lost at restart; it is not a server
quota, durable cache, or shared process-wide rate limiter. Debug tool results show
selected origin, HTTP status and cooldown source/duration where available.

`src/tool/web/search/engines/searxng/instances.json` is a dated candidate snapshot,
not a list of approved destinations or a runtime dependency. Refresh it offline
from the official `https://searx.space/data/instances.json` using
`scripts/update_searxng_catalog.py --input RAW --output SNAPSHOT --limit 20
--collected-at UTC_ISO`. Existing dated qualification is retained unless
`--reset-qualification` is supplied. Never treat the catalog alone as proof of
JSON access, operator permission or independent quotas.

Offline checks and opt-in probes:

```sh
cmake --build build --target octopus_tests octopus_tool_tests octopus_web_search_domain_tests
ctest --test-dir build -R 'web-search|tool-conformance|tool-module-registration' --output-on-failure
cmake --build build --target octopus_web_search_probe octopus_web_search_module_probe
./build/test/octopus_web_search_probe models/Qwen3.5-4B-Q4_K_M.gguf build/share/octopus/tools proposed
```

`web-search-domain-dip` compiles/tests the core with an injected fake engine,
without libcurl or concrete adapters. `web-search-http-fixture` checks GET,
headers, UTF-8 parameter encoding, TLS, redirects, gzip bounds, timeout,
cancellation and the actual native module on disposable HTTPS. Standalone
transport/module fixture cases skip without the wrapper. Default CTest never
queries the public instance. Recorded sanitized Lumy JSON subsets live under
`tests/tools/web/search/fixtures/` with capture provenance.

The Qwen probe uses the real model/full catalog and the actual search domain
and adapter over fake HTTP; all other tool handlers are simulated. It never
executes shell or public requests;
it records calls, correlation, continuation inclusion, full prompt tokens,
generation tokens, answers, fake HTTP attempt counts and time. Optional case selection/source-count controls
remain. `OCTOPUS_WEB_PROBE_REPLAY` accepts a recorded module result with
`captured_at` and `payload`; select `replay-news` for success or `replay-error`
for an instance error. This does not perform a live search. Exit zero alone is
not semantic acceptance. The separate `octopus_web_search_module_probe TOOL_ROOT
JSON_ARGUMENTS` executes exactly one real module request; it is opt-in and can
access the public endpoint when invoked. No fetch or article verification exists.

## Tools

The independent `octopus_tool` library discovers version-2 JSON manifests under
category/name directories and loads adjacent native `tool` modules. Modules use
ABI v5 (`octopusToolModule`), a compatible C++ ABI and nlohmann_json version;
earlier ABIs are rejected and all distributed modules must be rebuilt together.
Modules are trusted code loaded into the Octopus process.

Manifest v2 requires `output_schema` and rejects unknown fields; version 1 is
rejected. Argument and output schemas use Draft-07,
validated against the embedded metaschema and compiled through Conan
`json-schema-validator/2.4.0`, retaining `nlohmann_json/3.11.3`. Missing `$schema`
means Draft-07; other declared dialects and unresolved external references are
rejected. Internal references work. `format` is annotation-only and defaults
are not applied. Arguments must use an object schema; output may use any JSON
type. Registry dispatch validates the schema, then optional module semantics,
then consults the mandatory security policy before invoking the handler.
The module table requires `execute` and optionally provides `label` and
`validate_semantics`; the executor validates every returned output before it
is observed. Output validation failure is a contract violation and does not
roll back or retry effects already performed. Cancellation remains cooperative
while the handler runs.

`misc.hello_world` accepts an empty object and retains its greeting/random-number
text. `os.exec` accepts one required nonempty shell command string:

```json
{"command":"printf '%s\\n' 'hello world' | cat"}
```

The command runs as `/bin/sh -c` with shell expansion, pipelines and redirection
active. Embedded NUL and an empty string are invalid; whitespace-only commands
are valid shell no-ops. The shell inherits cwd and an environment snapshot and
receives EOF from `/dev/null` on stdin. Stdout/stderr use separate pipes drained
together with `poll`; neither stream is interactive. This contract replaces
`program`/`args` and does not accept the previous format.

Handlers return success, domain failure or cancellation with optional output.
Success requires output; failure or cancellation may retain validated partial
output. `resultPayload` builds the common JSON envelope for chat and other
clients; a success is `{"status":"success","output":...}`. Error outcomes
contain `error` with `code`, `message`, and optional `details`; `output` is
omitted when unavailable, distinct from a JSON null output. Common errors are
created centrally with fixed codes and messages. A tool defines domain errors
with a suffix and message; the executor validates and prefixes its identity
(e.g. `os.exec.nonzero_exit`). IDs remain correlated by the surrounding call.
The executor preserves a cancellation even if its partial payload violates the
schema, discarding that payload and reporting `contract_violation`.
Modules are trusted native code: schema validation is not isolation.
For `os.exec`, output is an object containing nullable `exit_code` and `signal`,
`stdout`, `stderr`, `stdout_truncated`, `stderr_truncated` and
`capture_incomplete`. Exit code zero is success; nonzero exit, signal termination
and spawn/I/O errors are failures. Exit code and signal describe the shell
process: a command terminated by a signal can instead produce a shell exit
code. Stderr alone does not indicate failure.
Cancellation returns `cancelled` with partial output after process cleanup.

Retention is bounded during capture to 8,192 bytes and 200 lines per stream.
A final unterminated line counts as a line. Exact limits alone do not imply
truncation; extra observed bytes do. Excess output is drained and discarded
while the child runs. Invalid UTF-8 becomes U+FFFD, fragments at a truncation
boundary are dropped, and normalized text also respects the byte ceiling.
After the direct child exits, final draining has a bounded budget; a descendant
keeping a writer open sets `capture_incomplete` rather than blocking forever.
Closing those readers can cause SIGPIPE in later descendant writes.

The child owns a separate process group with an empty signal mask and default
SIGINT/SIGTERM/SIGPIPE dispositions. Cancellation sends SIGKILL to the owned
group and reaps the direct child. Other exit/error paths retain cleanup
responsibility through RAII. Descendants escaping the group are not guaranteed
to stop. No timeout, cwd/env overrides, stdin interaction, PTY, job management,
or sandbox is implemented. Linux is verified; BSD/macOS support is not
claimed. Pipe creation uses POSIX `pipe` plus `fcntl`, with
serial launches; atomic descriptor protection for concurrent launches is not
promised. The descriptor wrapper follows Linux close/EINTR behavior.

Every dispatched handler receives executor-measured, optional steady-clock
duration, including handler failures and cancellation. Rejections before
handler entry have no duration. Optional synchronous activity observers receive
correlated start, detail and end events; their exceptions and descriptor errors
cannot change operational results. The CLI immediately shows a muted bullet,
action and target, then appends elapsed time when execution finishes. Times up
to 1000 ms use integer milliseconds; longer times use seconds with one decimal.
Failures show the complete command in red when color is supported and end with the
elapsed time and `error.`; cancellation remains explicit. The `os.exec` preview
shows the command string without modifying it. Long actions wrap to the terminal
width. Consecutive tool lines stay adjacent, while a blank line separates the
spinner and assistant prose from surrounding content. While `os.exec` runs, a
bounded output area shows up to two labeled tail lines. Tool previews, details
and the blank separator before assistant text use the same response background
when available. Labels use an explicit muted foreground blended equally from the
terminal foreground and the response background; errors remain red.
Foreground detection uses OSC 10 or the approximate `COLORFGBG` palette, with
a contrast-based neutral fallback when unavailable. The OSC 10/11 query shares
a 100 ms deadline and is skipped if input is already pending; input arriving
during the query may be consumed. The renderer sanitizes controls and clips by
terminal cells. Details are cleared
at completion; resizing abandons multiline redraw and falls back to a single
line. Activity is suppressed without interactive cursor/erase support or a
usable width and while tool debugging is enabled. These presentation details
are not added to model history.

CLI requests identify the local operating system through POSIX `uname` when
available and state that tools run on this computer. Shared model-neutral
instructions ask the model to assess tool needs for every request without
requiring users to name tools, answer directly when tools are unnecessary,
and keep that assessment internal. They also ask it to use local evidence and
revise its approach after
command errors and answer once enough information is available. These are
model instructions; the existing eight-round runtime limit remains enforced.
The catalog and developer prompt describe the single shell-command field and
show shell syntax. They also ask the model to inspect exit codes and diagnostics,
prefer local files/interfaces for machine facts, distinguish a local interface IP
from a public-IP lookup, and use a compact default process table. These
instructions do not guarantee correct commands or factual answers.

The CLI authorizes every validated call through `CapabilitySecurityPolicy`.
`misc.hello_world` declares no capabilities and runs without prompting;
`os.exec` declares `process.exec` and requires approval for each complete shell
command. Its prompt is separated from the user message by a blank line, styles
`os.exec` as inline code, and shows the complete command on its own line in a
muted foreground derived from terminal capabilities. The prompt also uses the
agent response background and label color treatment. Terminal control
characters are escaped; other approved tools use a generic prompt with escaped
arguments. Only `y`, `Y`, `yes` or `YES` approves, while Enter and other
responses deny. A denial stops the current turn without another inference;
remaining calls are marked cancelled and the CLI returns to user input without
an assistant reply, leaving a blank line before the next `>`.
Ctrl+C cancels the turn. If stdin or stdout is not an interactive terminal,
sensitive calls are denied without consuming chat input. Approval is not saved.
Unknown permissions are denied. Permission declarations have a dotted lowercase
identifier syntax and may not repeat. This policy assumes trusted in-process
modules declare their capabilities correctly: it is not a sandbox and shell
approval permits everything the command can do as the user. `AllowAllSecurityPolicy`
remains available for explicit embedding and tests. Interactive chat executes
calls serially with at most eight tool rounds per turn. If the round limit is reached or the model emits an
invalid response, chat reports the interruption and accepts another question.
Previously executed calls and their correlated results remain in the session;
the rejected proposal is not executed. Compilation or inference failures remain
fatal to the CLI session. One-shot `ask` does not use tools and retains its
existing failure behavior. Tool result serialization replaces invalid UTF-8 in
output with the replacement character; valid results are preserved. Native
modules run in-process and are not isolated from crashes.

Tool sources and manifests live under `src/tool/<category>/<name>/`, alongside
the tool infrastructure files in `src/tool/`. Deterministic fixtures live under
`tests/tools/<category>/<name>/`. CMake builds/installs each module next to its
manifest under `share/octopus/tools`. The CLI resolves resources relative to
the executable, independently of cwd. Tests require no model or llama linkage:

```bash
cmake --build build --target octopus_tool_tests
./build/test/octopus_tool_tests
```

New distributed tools use one CMake registration for their module, manifest and
conformance sources:

```cmake
octopus_add_tool(octopus_tool_fs_read CATEGORY fs NAME read
        SOURCES src/tool/fs/read/main.cpp
        CONFORMANCE tests/tools/fs/read/read_test.cpp)
```

With `BUILD_TESTING=ON`, conformance sources are required. Their Catch2 case uses
`[tool-conformance][fs.read]` and calls `octopus::test::checkConformance` from
`test/tool/support/conformance.hpp`. Supply named argument scenarios, expected
statuses and optional result assertions. Include invalid arguments and at least
one invocation with valid arguments; the helper also checks policy denial and
cancellation before execution, call correlation and the common result envelope.
The builtin cases include successful results; operational failures can preserve
validated partial output. Keep process lifecycle and other tool-specific tests
alongside these cases.

Each registered identity has a CTest gate; no matching tagged cases fails the
check instead of silently passing an empty source. An ABI-v4 negative fixture
exercises output-schema rejection through the real loader/executor. These tests
verify supplied scenarios, not every possible handler result or native-code
isolation. Fixtures are not installed, and `BUILD_TESTING=OFF` does not require
finding Catch2 in CMake (the existing Conan requirements remain unchanged). Run
the conformance gates with:

```bash
ctest --test-dir build -R 'tool-conformance|tool-module-registration' --output-on-failure
```

The Qwen XML parser receives the advertised catalog, preserving declared string
parameters and JSON-decoding explicitly non-string types. This preserves structured non-string parameters for tools that declare them;
schema enforcement remains in the executor. Other parsers can retain their existing context-free implementation.

Opt-in real-model probes verify executor output in continuation prompts:

```bash
cmake --build build --target octopus_tool_call_probe
./build/test/octopus_tool_call_probe ./models/Qwen3.5-4B-Q4_K_M.gguf ./build/share/octopus/tools
./build/test/octopus_tool_call_probe ./models/Qwen3.5-4B-Q4_K_M.gguf ./build/share/octopus/tools os.exec
./build/test/octopus_tool_call_probe ./models/Qwen3.5-4B-Q4_K_M.gguf ./build/share/octopus/tools uptime
```

The default probe checks two hello calls and a normal turn. The `os.exec` mode
requests a `printf` command, checks actual structured stdout/exit status and its
presence in the continuation prompt, then checks the final answer. Use the
corresponding build directory for the local Vulkan preset.

The `uptime` probe uses the natural-language question “Há quanto tempo meu PC tá
ligado?” with the CLI token budget, prints calls/results even on failure, and
requires successful local command output in a continuation prompt. Inspect its
trace and final answer when evaluating command selection and recovery; a
successful process alone does not prove the answer is accurate.

### Temporary tool diagnostics

Run interactive chat with `OCTOPUS_DEBUG_TOOLS=1` to print JSON records to
stderr for each generation and tool result, including rejected arguments and
launch errors:

```bash
OCTOPUS_DEBUG_TOOLS=1 ./build/local-amd-vulkan-debug/octo
# Optionally keep the diagnostic stream separate:
OCTOPUS_DEBUG_TOOLS=1 ./build/local-amd-vulkan-debug/octo 2>debug-tools.log
```

Tool records (`event: tool_result`) include `call_id`, `tool`, `arguments`,
`status`, `output` and `duration_ms`. Duration comes from the executor and is
null when the handler was never started.
For `os.exec`, `output` includes the command's exit code, stdout and stderr.
Tool status `success` means the command exited with code zero; nonzero exits
and signals are failures. Diagnostics are off unless the value is exactly `1`,
replace the transient spinner while enabled, and do not enter model history or
change tool execution. Records are emitted after each outcome; this is a small
chat diagnostic switch, not a raw inference trace or an execution timeout.

Generation records (`event: generation`) include `duration_ms`,
`generated_tokens`, `finish_reason`, `tool_calls` and `status` (plus `error` on
failure). Unavailable counts/reasons on failure are null. Both event types carry
`turn` and `round` to group measurements; the final answer is also a generation,
usually with zero tool calls. Counts are generated output tokens, not input
tokens. All timings use a monotonic clock and serialize milliseconds with
fractional precision.

Generation timing wraps the LLM completion request, including prompt/template
compilation, backend context setup, prompt evaluation, output generation,
parsing and cleanup. It does not isolate GPU decode time. Tool timing includes
handler cleanup but excludes validation/authorization. Model startup, user input,
UI rendering and diagnostic writes are outside these measurements. Compare
generation totals, tool totals, call counts and failed outcomes before choosing
an optimization. Metrics never enter the model history.
