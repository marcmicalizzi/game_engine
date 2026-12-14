// W227 (main_thread_call.h; water_live.md, "Beside baked water"): the window's load asks the main
// thread to run what uses the device's queue, here a live domain's trial, and waits for its answer.
// No window and no device: one thread asks, this one answers. No case depends on which thread gets
// somewhere first: each holds an outcome that is the same in every order.

#include "../main_thread_call.h"

#include <doctest/doctest.h>

#include <atomic>
#include <string>
#include <thread>

using namespace engine;

namespace {

struct Question {
  std::thread::id ran_on{};
  bool answer = true;
  const char* why = "";
  u32 runs = 0;
};

bool run_question(void* context, std::string& why) {
  Question& q = *static_cast<Question*>(context);
  q.ran_on = std::this_thread::get_id();
  ++q.runs;
  why = q.why;
  return q.answer;
}

}  // namespace

TEST_CASE("engine-view: the main thread answers the load thread's question, on itself") {
  view::MainThreadCall hand;
  hand.open();
  for (const bool yes : {true, false}) {
    Question q;
    q.answer = yes;
    q.why = yes ? "" : "the device refused it";
    std::atomic<bool> finished{false};
    bool got = !yes;
    std::string why;
    std::thread asker([&] {
      got = hand.ask(&run_question, &q, why);
      finished.store(true, std::memory_order_release);
    });
    // The main thread's loop: serve until the asker has its answer (it cannot have one unserved).
    while (!finished.load(std::memory_order_acquire)) {
      if (!hand.serve()) std::this_thread::yield();
    }
    asker.join();
    CHECK(got == yes);
    CHECK(why == q.why);
    CHECK(q.runs == 1u);
    CHECK(q.ran_on == std::this_thread::get_id());  // run here, not on the asker
  }
  hand.close();
}

TEST_CASE("engine-view: a closed hand-over answers no with a sentence, never leaving one waiting") {
  view::MainThreadCall hand;
  // Never opened: no at once, the question not run.
  Question never;
  std::string why;
  CHECK_FALSE(hand.ask(&run_question, &never, why));
  CHECK(why == view::k_main_thread_closed);
  CHECK(never.runs == 0u);
  // Opened, and closed while a question waits unserved: the close waits until the ask is held,
  // so it meets a waiting request in every thread order; the asker gets no and the sentence, and
  // the question is not run.
  hand.open();
  Question waiting;
  bool got = true;
  std::string closed_why;
  std::thread asker([&] { got = hand.ask(&run_question, &waiting, closed_why); });
  while (!hand.pending())
    std::this_thread::yield();
  hand.close();
  asker.join();
  CHECK_FALSE(got);
  CHECK(closed_why == view::k_main_thread_closed);
  CHECK(waiting.runs == 0u);
  // Closed stays closed: a later ask answers no at once with the sentence; a serve runs nothing.
  CHECK_FALSE(hand.serve());
  Question later;
  std::string later_why;
  CHECK_FALSE(hand.ask(&run_question, &later, later_why));
  CHECK(later_why == view::k_main_thread_closed);
  CHECK(later.runs == 0u);
  CHECK_FALSE(hand.pending());
}
