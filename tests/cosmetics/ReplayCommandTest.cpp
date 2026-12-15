/**
 * @file ReplayCommandTest.cpp
 * @brief Host test for `/replay` parsing.
 *
 * <p>The parser decides whether a packet is swallowed. A false positive eats a command the server
 * needed (a `/replaytime` plugin command, say), and a false negative sends `/replay start` to the
 * server as an unknown command. Both are covered here rather than discovered in a match.
 */

#include <cstdio>
#include <cstdlib>
#include <string_view>

#include "pl/replay/ReplayCommand.hpp"

namespace {

int checks = 0;

void expect(bool condition, const char *what) {
  ++checks;
  if (!condition) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    std::abort();
  }
}

using pl::replay::ParseReplayCommand;
using pl::replay::ReplayVerb;

void otherCommandsAreNotOurs() {
  expect(ParseReplayCommand("/time set day").verb == ReplayVerb::None, "/time is forwarded");
  expect(ParseReplayCommand("/replaytime").verb == ReplayVerb::None,
         "a longer command word is not ours");
  expect(ParseReplayCommand("/replaytime 3").verb == ReplayVerb::None,
         "nor is one with an argument");
  expect(ParseReplayCommand("hello").verb == ReplayVerb::None, "plain chat is forwarded");
  expect(ParseReplayCommand("").verb == ReplayVerb::None, "an empty line is forwarded");
  expect(ParseReplayCommand("/").verb == ReplayVerb::None, "a lone slash is forwarded");
}

void theVerbsParse() {
  expect(ParseReplayCommand("/replay start").verb == ReplayVerb::Start, "start");
  expect(ParseReplayCommand("/replay stop").verb == ReplayVerb::Stop, "stop");
  expect(ParseReplayCommand("/replay status").verb == ReplayVerb::Status, "status");
  expect(ParseReplayCommand("/replay list").verb == ReplayVerb::List, "list");
  expect(ParseReplayCommand("/replay help").verb == ReplayVerb::Help, "help");
  expect(ParseReplayCommand("/replay").verb == ReplayVerb::Help, "a bare /replay is usage");
}

void caseAndSpacingDoNotMatter() {
  expect(ParseReplayCommand("  /REPLAY Start  ").verb == ReplayVerb::Start,
         "case and surrounding spaces are ignored");
  expect(ParseReplayCommand("/Replay STOP").verb == ReplayVerb::Stop, "the verb is lowercased");
  expect(ParseReplayCommand("/replay    status").verb == ReplayVerb::Status,
         "extra spaces are trimmed");
}

void anUnknownVerbIsUsageNotASwallowOfSomethingElse() {
  const auto command = ParseReplayCommand("/replay dance");
  expect(command.verb == ReplayVerb::Help, "an unknown verb answers with usage");
  expect(command.argument == "dance", "and the argument is kept for the log");
}

void everyReplayLineIsOurs() {
  for (std::string_view line : {"/replay", "/replay start", "/replay stop", "/replay status",
                                "/replay list", "/replay help", "/replay dance"}) {
    expect(pl::replay::IsReplayCommand(line), "a /replay line is swallowed");
  }
  expect(!pl::replay::IsReplayCommand("/replaytime"), "/replaytime is not swallowed");
  expect(!pl::replay::IsReplayCommand("/say hi"), "/say is not swallowed");
}

void theUsageLineNamesEveryVerb() {
  const std::string_view usage = pl::replay::ReplayUsageLine();
  expect(usage.find("start") != std::string_view::npos, "usage names start");
  expect(usage.find("stop") != std::string_view::npos, "usage names stop");
  expect(usage.find("status") != std::string_view::npos, "usage names status");
  expect(usage.find("list") != std::string_view::npos, "usage names list");
}

}  // namespace

int main() {
  otherCommandsAreNotOurs();
  theVerbsParse();
  caseAndSpacingDoNotMatter();
  anUnknownVerbIsUsageNotASwallowOfSomethingElse();
  everyReplayLineIsOurs();
  theUsageLineNamesEveryVerb();
  std::printf("ReplayCommandTest: %d checks passed\n", checks);
  return 0;
}
