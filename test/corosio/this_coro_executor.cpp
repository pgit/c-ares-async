// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// A coroutine starts work on the executor capy::this_coro::executor yields, stops it, and
// completes without waiting for it. The numbers are the order structured concurrency would give;
// the stopped work prints "1 finished" last, after the frame its executor_ref points into is gone.
//
//    this_coro_executor           frames from new_delete_resource(): heap-use-after-free in ASan
//    this_coro_executor pooled    the context's frame allocator: quiet, the freed frame is reused
//    this_coro_executor combinator  when_all instead of run_async, see combinator() below
//
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/when_all.hpp>
#include <boost/capy/when_any.hpp>

#include <boost/corosio/delay.hpp>
#include <boost/corosio/io_context.hpp>

#include <chrono>
#include <iostream>
#include <memory_resource>
#include <stop_token>
#include <string_view>
#include "boost/capy/error.hpp"

namespace capy = boost::capy;
namespace corosio = boost::corosio;

template <typename Context>
static std::size_t run(Context& context)
{
#if defined(GITHUB_ACTIONS) || defined(NDEBUG)
   return context.run();
#else
   using namespace std::chrono;

   std::size_t i = 0;
   auto t0 = steady_clock::now();
   for (i = 0; context.run_one(); ++i)
   {
      auto t1 = steady_clock::now();
      auto dt = duration_cast<milliseconds>(t1 - t0);
      t0 = t1;
      // clang-format off
      if (dt < 10ms)
         std::cout << "--- " << i << " ------------------------------------------------------------------------\n";
      else
         std::cout << "\x1b[1;31m--- " << i << " (" << dt.count() << "ms) ----------------------------------------------------------------\x1b[0m\n";
      // clang-format on
   }

   return i;
#endif
}

namespace
{
struct yield
{
   boost::capy::continuation continuation;

   bool await_ready() const noexcept { return false; }
   std::coroutine_handle<> await_suspend(std::coroutine_handle<> h,
                                         const boost::capy::await_context* env)
   {
      continuation.h = h;
      continuation.owner = env->owner;
      env->executor.post(continuation);
      return std::noop_coroutine();
   }
   void await_resume() const noexcept {}
};
} // namespace

static capy::task<void> this_coro(char instance)
{
#if 0
   auto executor(co_await capy::this_coro::executor);
#else
   auto ref = co_await capy::this_coro::executor;
   capy::any_executor executor = *ref.target<corosio::io_context::executor_type>();
#endif

   std::cout << "0 running " << instance << "\n";

   std::stop_source stop;
   capy::run_async(executor, stop.get_token())([](char instance) -> capy::task<void> { //
      std::ignore = co_await corosio::delay(std::chrono::hours(1));
      auto token = co_await capy::this_coro::stop_token;
      if (token.stop_requested())
         std::cout << "1 stop requested";
      else
         std::cout << "1 finished";
      std::cout << " (" << instance << ")\n";
   }(instance));
   std::cout << "0 requesting stop (" << instance << ")\n";
   stop.request_stop();
   // co_await yield(); // without this yield, structured concurrency (and ASAN) fails
   co_return;
}

//
// The same two pieces of work without run_async: when_all runs both as children of the combinator,
// one simulating the resolver's background work, the other stopping it. The background work gets a
// stop token of its own through capy::run(), as run_async gave it one above, and when_all does not
// complete before it has finished -- so "1 stop requested" comes before "2 coro done".
//
static capy::task<capy::results<>> background(char instance)
{
   std::ignore = co_await corosio::delay(std::chrono::hours(1));
   auto token = co_await capy::this_coro::stop_token;
   if (token.stop_requested())
      std::cout << "1 stop requested";
   else
      std::cout << "1 finished";
   std::cout << " (" << instance << ")\n";
   co_return capy::results<>{};
}

static capy::task<capy::results<>> stopper(char instance, std::stop_source stop)
{
   std::cout << "0 requesting stop (" << instance << ")\n";
   stop.request_stop();
   co_return capy::results<>{};
}

static capy::task<capy::results<>> stopper(char instance)
{
   std::cout << "0 requesting stop (" << instance << ")\n";
   // co_return capy::error::canceled;
   co_return {};
}

static capy::task<void> combinator(char instance)
{
   std::cout << "0 running " << instance << "\n";

#if 0
   std::stop_source stop;
   [[maybe_unused]] auto [ec, from_background, from_stopper] =
      co_await capy::when_all(capy::run(stop.get_token())(background(instance)),
                              stopper(instance, stop));
   std::cout << "1 joined (" << instance << "): " << ec.message() << "\n";
#else
   [[maybe_unused]] auto ec = co_await capy::when_any(
      stopper(instance), std::invoke(
                            [](char instance) -> capy::task<capy::results<>> {
                               co_return co_await background(instance);
                            },
                            instance));
   std::cout << "1 joined (" << instance << "): " << ec.index() << "\n";
#endif
}

int main(int argc, char* argv[])
{
   corosio::io_context context;

   std::pmr::memory_resource* mr = std::pmr::new_delete_resource();
   auto coroutine = this_coro;
   for (int i = 1; i < argc; ++i)
   {
      if (std::string_view(argv[i]) == "pooled")
         mr = context.get_frame_allocator();
      else if (std::string_view(argv[i]) == "combinator")
         coroutine = combinator;
   }

   capy::run_async(context.get_executor(), mr, [&]() { //
      // context.run_one();
      std::cout << "2 coro done (A)\n";
   })(coroutine('A'));

   capy::run_async(context.get_executor(), mr, [&]() { //
      // context.run_one();
      std::cout << "2 coro done (B)\n";
   })(coroutine('B'));

   // context.run();
   run(context);
   std::cout << "3 done" << '\n';
}
