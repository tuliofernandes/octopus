#include "fixture_support.hpp"
#include "models/alibaba/qwen3_5/integration.hpp"
#include "octopus/chat/runtime.hpp"
#include "octopus/cli/ask.hpp"
#include "octopus/inference/backend/llama_cpp_backend.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace {

using namespace octopus;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr int kMaxTokens = 128;
constexpr int kGpuLayers = 99;
constexpr auto kTurnTime = "2026-01-01T00:00:00Z";

double milliseconds(Clock::duration elapsed) {
    return std::chrono::duration<double, std::milli>(elapsed).count();
}

void emit(const Json &event) {
    std::cout << event.dump(-1, ' ', false, Json::error_handler_t::replace) << std::endl;
}

void writeCsvRow(std::ostream &output, std::initializer_list<Json> row) {
    const char *separator = "";
    for (const auto &cell : row) {
        output << separator;
        separator = ",";
        const auto text = cell.is_string()
                              ? cell.get<std::string>()
                              : cell.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (text.find_first_of(",\"\r\n") == std::string::npos) {
            output << text;
            continue;
        }
        output << '"';
        for (const char character : text) {
            if (character == '"')
                output << '"';
            output << character;
        }
        output << '"';
    }
    output << "\r\n";
}

void explainFailure(const Json &turn, std::ostream &reason) {
    if (turn.at("status") != turn.at("expected_status"))
        reason << "ended as " << turn.at("status").get<std::string>() << " (expected "
               << turn.at("expected_status").get<std::string>() << "). ";
    if (turn.contains("error"))
        reason << "runtime error: " << turn.at("error").get<std::string>() << ". ";
    if (!turn.at("attempts_match").get<bool>()) {
        const auto actual = turn.at("tool_attempts").get<std::size_t>();
        const auto expected = turn.at("expected_tool_attempts").get<std::size_t>();
        if (actual != expected)
            reason << "made " << actual << " tool calls (expected " << expected << "). ";
        else
            reason << "tool calls or results differed from the expected sequence. ";
    }
    for (const auto &value : turn.at("missing_answer_values"))
        reason << "answer is missing " << value.dump() << ". ";
    for (const auto &value : turn.value("unexpected_answer_values", Json::array()))
        reason << "answer contains forbidden " << value.dump() << ". ";
    const auto missing_patterns = turn.value("missing_answer_patterns", Json::array()).size();
    if (missing_patterns)
        reason << "answer failed " << missing_patterns << " required text pattern checks. ";
}

void writeSummary(std::ostream &output, const Json &summary) {
    writeCsvRow(output,
                {"case", "result", "why_failed", "elapsed_ms", "tool_calls", "description"});
    for (const auto &fixture : summary.at("results")) {
        std::ostringstream reason;
        double elapsed = 0;
        std::size_t calls = 0;
        for (const auto &turn : fixture.at("turns")) {
            elapsed += turn.at("ms").get<double>();
            calls += turn.at("tool_attempts").get<std::size_t>();
            if (!turn.at("fixture_match").get<bool>()) {
                reason << "Turn " << turn.at("turn") << ": ";
                explainFailure(turn, reason);
            }
        }
        auto explanation = reason.str();
        if (!explanation.empty())
            explanation.pop_back();
        writeCsvRow(output,
                    {fixture.at("id"), fixture.at("fixture_match").get<bool>() ? "PASS" : "FAIL",
                     explanation, elapsed, calls, fixture.at("description")});
    }
    const auto score = summary.at("overall_score").get<double>();
    std::ostringstream formatted_score;
    formatted_score << std::fixed << std::setprecision(2) << score << "/100";
    writeCsvRow(output, {"OVERALL", formatted_score.str(), "", "", "",
                         summary.at("fixture_matches").dump() + " of " +
                             summary.at("cases").dump() + " cases passed (equal weight)."});
}

std::filesystem::path publishSummary(const std::filesystem::path &directory,
                                     const std::filesystem::path &model, const Json &summary) {
    std::filesystem::create_directories(directory);
    const auto destination = directory / (model.stem().string() + ".csv");
    auto pattern = (directory / ".eval-XXXXXX").string();
    if (!mkdtemp(pattern.data()))
        throw std::runtime_error("could not create temporary eval directory: " +
                                 directory.string());

    const std::filesystem::path scratch(pattern);
    const auto temporary = scratch / "summary.csv";
    try {
        std::ofstream output;
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.open(temporary);
        writeSummary(output, summary);
        output.close();
        std::filesystem::rename(temporary, destination);
    } catch (...) {
        std::error_code ignored;
        std::filesystem::remove_all(scratch, ignored);
        throw;
    }
    std::error_code ignored;
    std::filesystem::remove(scratch, ignored);
    return destination;
}

const char *name(llm::FinishReason reason) {
    switch (reason) {
    case llm::FinishReason::Stop:
        return "stop";
    case llm::FinishReason::MaxTokens:
        return "max_tokens";
    case llm::FinishReason::EndOfGeneration:
        return "end_of_generation";
    case llm::FinishReason::LoopDetected:
        return "loop_detected";
    case llm::FinishReason::Cancelled:
        return "cancelled";
    }
    return "unknown";
}

const char *name(chat::TurnStatus status) {
    switch (status) {
    case chat::TurnStatus::Completed:
        return "completed";
    case chat::TurnStatus::Cancelled:
        return "cancelled";
    case chat::TurnStatus::Denied:
        return "denied";
    case chat::TurnStatus::InterruptedBudget:
        return "interrupted_budget";
    case chat::TurnStatus::InterruptedProtocol:
        return "interrupted_protocol";
    case chat::TurnStatus::InfrastructureFailure:
        return "infrastructure_failure";
    }
    return "unknown";
}

class ObservedModel final : public llm::PromptCompiler, public llm::InferenceBackend {
  public:
    ObservedModel(const llm::PromptCompiler &compiler, llm::InferenceBackend &backend)
        : compiler_(compiler), backend_(backend) {}

    mutable bool tools_available = false;
    mutable Json raw;

    llm::CompileResult compile(const llm::Conversation &conversation) const override {
        tools_available = !conversation.tools.empty();
        raw = nullptr;
        return compiler_.compile(conversation);
    }

    llm::InferenceResult generate(const llm::CompiledPrompt &prompt,
                                  const llm::GenerationOptions &options,
                                  const llm::CancellationToken *cancellation,
                                  llm::CompletionSink *sink) override {
        auto result = backend_.generate(prompt, options, cancellation, sink);
        if (result) {
            const auto &value = result.value();
            raw = {{"text", value.text},
                   {"finish_reason", name(value.finish_reason)},
                   {"tokens", value.generated_tokens}};
        }
        return result;
    }

  private:
    const llm::PromptCompiler &compiler_;
    llm::InferenceBackend &backend_;
};

/**
 * Use fixture results by argument so that different proposal orders can be
 * measured. A turn's explicit result overrides the shared lookup data.
 */
tool::Outcome lookup(const Json &suite, const Json &turn, const Json &arguments,
                     const std::string &identity) {
    for (const auto &attempt : turn.at("attempts"))
        if (attempt.at("arguments") == arguments)
            return eval::simulate(attempt.at("result"), identity);

    for (const auto &fixture : suite.at("cases"))
        for (const auto &fixture_turn : fixture.at("turns"))
            for (const auto &attempt : fixture_turn.at("attempts"))
                if (attempt.at("tool") == identity && attempt.at("arguments") == arguments &&
                    attempt.at("result").at("status") == "success")
                    return tool::Outcome::success(attempt.at("result").at("output"));

    return tool::Outcome::failure(
        tool::DomainError::make("unknown_project", "Unknown project. Check the spelling."));
}

Json runCase(const Json &suite, const Json &fixture, const tool::Definition &definition,
             const llm::CompletionRequest &base, llm::Runtime &llm, const ObservedModel &model) {
    const auto &turns = fixture.at("turns");
    std::size_t turn_index = 0;
    std::size_t attempt_index = 0;
    const bool use_manifest = fixture.contains("manifest_tool");
    tool::Registry registry;
    if (!registry.add(definition, [&](const Json &arguments, const core::CancellationToken *) {
            const auto &turn = turns.at(turn_index);
            if (!use_manifest)
                return lookup(suite, turn, arguments, definition.identity());

            const auto &attempts = turn.at("attempts");
            const auto index = attempt_index++;
            if (index < attempts.size() && eval::matchesArguments(attempts.at(index), arguments))
                return eval::simulate(attempts.at(index).at("result"), definition.identity());
            return eval::unexpectedCall();
        }))
        throw std::runtime_error("could not register simulated lookup");

    tool::AllowAllSecurityPolicy policy;
    tool::Executor executor(registry, policy);
    const auto round_limit = fixture.value("round_limit", std::size_t{8});
    chat::Runtime chat(llm, registry, executor, base, round_limit, [] { return kTurnTime; });

    bool fixture_match = true;
    Json results = Json::array();
    for (; turn_index < turns.size(); ++turn_index) {
        attempt_index = 0;
        const auto &turn = turns.at(turn_index);
        const Json key{{"case", fixture.at("id")}, {"turn", turn_index + 1}};
        auto event = [&](const char *kind) {
            auto record = key;
            record["event"] = kind;
            return record;
        };
        auto start = event("turn_start");
        start["input"] = turn.at("user");
        start["round_limit"] = round_limit;
        emit(start);

        Json attempts = Json::array();
        bool tool_free_finalization = false;
        std::size_t generations = 0;
        const auto begin = Clock::now();
        const auto result = chat.turn(
            turn.at("user"), nullptr, nullptr, nullptr,
            [&](const tool::Call &call, const Json &payload, auto duration) {
                const Json attempt{
                    {"tool", call.identity}, {"arguments", call.arguments}, {"result", payload}};
                attempts.push_back(attempt);
                auto record = event("tool_result");
                record.update(attempt);
                record["id"] = call.id;
                record["handler_ms"] = duration ? Json(milliseconds(*duration)) : Json(nullptr);
                emit(record);
            },
            [&](Clock::duration elapsed, const llm::CompletionResult &completion) {
                auto record = event("generation");
                record["generation"] = ++generations;
                record["ms"] = milliseconds(elapsed);
                record["tools_available"] = model.tools_available;
                record["raw"] = model.raw;
                tool_free_finalization |= !model.tools_available;
                if (completion) {
                    record["proposals"] = Json::array();
                    for (const auto &call : completion.value().response.tool_calls)
                        record["proposals"].push_back(
                            {{"tool", call.identity}, {"arguments", call.arguments}});
                } else {
                    record["error"] = completion.error();
                    record["invalid_response"] =
                        completion.failureKind() == llm::FailureKind::InvalidResponse;
                }
                emit(record);
            });
        if (result.status == chat::TurnStatus::InfrastructureFailure)
            throw std::runtime_error(result.error());
        auto end = event("turn_end");
        end["ms"] = milliseconds(Clock::now() - begin);
        end["status"] = name(result.status);
        end["round_limit_reached"] =
            tool_free_finalization || result.status == chat::TurnStatus::InterruptedBudget;
        const auto &expected = turn.at("attempts");
        bool attempts_match = attempts.size() == expected.size();
        for (std::size_t i = 0; attempts_match && i < attempts.size(); ++i) {
            const auto &actual = attempts.at(i);
            const auto &attempt = expected.at(i);
            attempts_match = actual.at("tool") == attempt.at("tool") &&
                             actual.at("result") == attempt.at("result") &&
                             eval::matchesArguments(attempt, actual.at("arguments"));
        }
        end["attempts_match"] = attempts_match;
        end["expected_attempts"] = turn.at("attempts");
        end["expected_status"] = turn.at("status");
        end["missing_answer_values"] = Json::array();
        const auto answer = result ? result.value().response.text : std::string{};
        for (const auto &value : turn.at("answer_contains"))
            if (answer.find(value.get<std::string>()) == std::string::npos)
                end["missing_answer_values"].push_back(value);
        if (turn.contains("answer_excludes")) {
            end["unexpected_answer_values"] = Json::array();
            for (const auto &value : turn.at("answer_excludes"))
                if (answer.find(value.get<std::string>()) != std::string::npos)
                    end["unexpected_answer_values"].push_back(value);
        }
        if (turn.contains("answer_patterns")) {
            end["missing_answer_patterns"] = Json::array();
            for (const auto &pattern : turn.at("answer_patterns"))
                if (!eval::matchesPattern(answer, pattern))
                    end["missing_answer_patterns"].push_back(pattern);
        }
        if (result) {
            end["answer"] = answer;
            end["finish_reason"] = name(result.value().finish_reason);
        } else {
            end["error"] = result.error();
        }
        const bool match = result.hasValue() && end["status"] == end["expected_status"] &&
                           attempts_match && end["missing_answer_values"].empty() &&
                           end.value("unexpected_answer_values", Json::array()).empty() &&
                           end.value("missing_answer_patterns", Json::array()).empty();
        end["fixture_match"] = match;
        fixture_match &= match;
        emit(end);
        end.erase("event");
        end.erase("case");
        end.erase("expected_attempts");
        end["tool_attempts"] = attempts.size();
        end["expected_tool_attempts"] = expected.size();
        end["generations"] = generations;
        results.push_back(std::move(end));
    }
    return {{"id", fixture.at("id")},
            {"description", fixture.at("description")},
            {"fixture_match", fixture_match},
            {"turns", results}};
}

} /* namespace */

int main(int argc, char **argv) {
    if (argc != 2 && argc != 3) {
        std::cerr << "usage: octopus_gguf_baseline MODEL [RESULTS_DIR]\n";
        return 2;
    }

    try {
        std::ifstream input(OCTOPUS_CHAT_FIXTURES);
        const auto suite = Json::parse(input);
        if (suite.at("version") != 1)
            throw std::runtime_error("expected chat fixtures v1");

        CliOptions options;
        options.n_predict = kMaxTokens;
        const auto base = makeConversationRequest(options, {});
        const auto &generation = base.generation;
        const Json run{{"event", "run_start"},
                       {"model", argv[1]},
                       {"fixture_version", suite.at("version")},
                       {"profile", "qwen3.5 metadata template, reasoning disabled"},
                       {"backend", "llama.cpp"},
                       {"requested_gpu_layers", kGpuLayers},
                       {"sampler", "greedy"},
                       {"max_tokens", generation.max_tokens},
                       {"repeat_last_n", generation.repeat_last_n},
                       {"repeat_penalty", generation.repeat_penalty},
                       {"frequency_penalty", generation.frequency_penalty},
                       {"presence_penalty", generation.presence_penalty},
                       {"turn_time", kTurnTime}};
        emit(run);

        const auto load_start = Clock::now();
        inference::LlamaCppBackend backend({argv[1], kGpuLayers, false});
        llm::ChatTemplateRequest preflight;
        preflight.messages.push_back({"user", "Reply with ready."});
        preflight.add_generation_prompt = true;
        preflight.reasoning = llm::TemplateReasoningPolicy::Disabled;
        const auto rendered = backend.render(preflight);
        if (!rendered)
            throw std::runtime_error(rendered.error());
        emit({{"event", "backend_initialized"}, {"ms", milliseconds(Clock::now() - load_start)}});
        models::alibaba::qwen3_5::Qwen35Integration qwen(backend);
        const auto &integration = qwen.modelIntegration();
        ObservedModel observed(integration.compiler(), backend);
        llm::ModelIntegration model(integration.capabilities(), observed, integration.parser());
        llm::Runtime llm(model, observed);

        std::size_t matches = 0;
        Json results = Json::array();
        for (const auto &fixture : suite.at("cases")) {
            auto result =
                runCase(suite, fixture, eval::definitionFor(suite, fixture), base, llm, observed);
            matches += result.at("fixture_match").get<bool>();
            results.push_back(std::move(result));
        }
        const auto cases = suite.at("cases").size();
        if (cases == 0)
            throw std::runtime_error("expected at least one fixture case");
        const auto overall_score = 100.0 * matches / cases;
        auto summary = run;
        summary.erase("event");
        summary["cases"] = cases;
        summary["fixture_matches"] = matches;
        summary["overall_score"] = overall_score;
        summary["results"] = std::move(results);
        const auto report =
            publishSummary(argc == 3 ? argv[2] : OCTOPUS_EVAL_RESULTS_DIR, argv[1], summary);
        std::cerr << "Eval summary: " << report << '\n';
        emit({{"event", "run_end"},
              {"cases", cases},
              {"fixture_matches", matches},
              {"overall_score", overall_score}});
        return matches == cases ? 0 : 1;
    } catch (const std::exception &error) {
        emit({{"event", "runner_error"}, {"error", error.what()}});
        return 2;
    }
}
