# Chat evaluation

Both modes read [fixtures-v1.json](fixtures-v1.json) and run the production
chat runtime with a simulated tool, `fixture.lookup`. The tool returns fixture
data from memory. Scenarios can also load the production manifest for `os.exec`
or `web.search` and register a simulated handler. The evals execute zero shell
commands or network requests through those handlers.

## Without GGUF · deterministic CTest

Catch2 plays the model responses in `script`. The `attempts` list supplies
the simulated tool outcomes and defines the expected calls and results in
order. The test also checks call/result correlation, turn status and expected
answer text. It runs offline with no model file.

From the product root:

```sh
cmake --preset ci-ninja-debug -DBUILD_TESTING=ON
cmake --build build --target octopus_chat_fixture_tests
ctest --test-dir build --output-on-failure -R '^Deterministic chat fixtures v1$'
```

## With GGUF · opt-in model evaluation

A local GGUF generates replies and chooses tool calls. The runner skips
`script` and uses `attempts` to supply simulated tool outcomes and check the
observed sequence. A correct answer can differ from the expected sequence,
for example when the model finds Atlas on its first try and skips the retry.

From the product root:

```sh
cmake --preset ci-ninja-debug -DBUILD_TESTING=ON
cmake --build build --target octopus_gguf_baseline
./test/eval/run.sh models/Qwen3.5-4B-Q4_K_M.gguf
./test/eval/run.sh models/Qwen3.5-9B-Q8_0.gguf
```

## Fixture examples

Each case has an ID and a list of turns. Turns in the same case share history.
A minimal direct-answer case looks like this.

```json
{
  "id": "direct-answer",
  "turns": [{
    "user": "Reply with the word ready.",
    "script": [{ "text": "ready" }],
    "attempts": [],
    "status": "completed",
    "answer_contains": ["ready"]
  }]
}
```

In `failure-then-corrected-proposal`, the script proposes `fixture.lookup`
for `Atla` and then for `Atlas`. The ordered attempts specify an
`unknown_project` error followed by a success returning `76345`. The last
scripted response and the answer check expect that value. The GGUF runner
ignores the script and selects simulated outcomes from the fixture arguments.

The manifest-backed cases cover uptime, correction after a nonzero exit,
source attribution, and refreshing then reusing search evidence. They use
`manifest_tool` to select the tool for a case. The deterministic test still
asserts exact scripted arguments. In GGUF mode, an attempt can use
`argument_pattern` to accept equivalent queries or commands in that position.
The correction case returns a nonzero exit on the first valid proposal, then
expects the second proposal to use the path in the diagnostic. Optional
`answer_excludes` and `answer_patterns` catch stale values and check value/URL
pairs on the same line.

## GGUF results

Each completed GGUF run creates one CSV summary under
`build/eval-results/`, named after the GGUF stem, for example
`Qwen3.5-4B-Q4_K_M.csv`. Each row is one test case. `result` is `PASS`
when every turn meets its expectations and `FAIL` otherwise.
`why_failed` identifies the failed turn and checks in plain language.
A useful answer can still fail a case that expects a specific tool sequence.
`elapsed_ms` and `tool_calls` are totals for that case. The last column,
`description`, states the goal of the case. The final `OVERALL` row reports
`100 × passed cases / total cases`, with every case weighted equally.
Latency and tool calls remain separate from the score. Compare scores from
the same fixtures and settings.
The JSONL stream
contains the full answers, tool results and checks for each turn.
Use the optional second argument to choose another results directory.
Rerunning a model replaces its previous summary there. Use separate
directories for models with the same filename or for runs you want to compare.

The script formats events as they arrive when `jq` is available and
streams raw JSONL otherwise. For raw JSONL on any system, call
`./build/test/octopus_gguf_baseline` directly with the same arguments.
The events include raw generations and correlated call IDs. Stderr includes
backend diagnostics and the summary path. Exit code 0 means every case
matched, 1 means a completed run contained fixture mismatches, and 2 means
invalid usage or a runner error, including model or template initialization
failure. Exit codes 0 and 1 publish a summary. A runner error leaves the
previous summary in place.
