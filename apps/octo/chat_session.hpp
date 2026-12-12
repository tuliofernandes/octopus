#pragma once

#include "octopus/cli/cli.hpp"
#include "octopus/llm/runtime.hpp"

int runChatSession(const octopus::CliOptions &options, octopus::llm::Runtime &runtime);
