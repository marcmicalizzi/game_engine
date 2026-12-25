#pragma once

// The tunable `io.queued_reads` held on for a scope and put back to its default (off) after it
// (roadmap W54): what a case that reads through the kernel's ring holds.

#include <foundation/tunables/tunables.h>

#include <doctest/doctest.h>

#include <string>

namespace engine::test {

struct QueuedReadsOn {
  tunables::Tunable* tunable = tunables::find("io.queued_reads");

  QueuedReadsOn() {
    REQUIRE(tunable != nullptr);
    REQUIRE(tunable->is_default());  // off unless a case holds it on
    std::string error;
    REQUIRE_MESSAGE(tunable->set_from_text("on", &error), error);
  }
  ~QueuedReadsOn() {
    if (tunable != nullptr) tunable->reset();
  }
  QueuedReadsOn(const QueuedReadsOn&) = delete;
  QueuedReadsOn& operator=(const QueuedReadsOn&) = delete;
};

}  // namespace engine::test
