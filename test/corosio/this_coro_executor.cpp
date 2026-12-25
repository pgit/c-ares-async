// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// What capy::this_coro::executor yields is a reference, an executor_ref into the frame of the
// run_async() that started the coroutine. Here a coroutine starts work on it, stops that work, and
// completes: once without waiting for the work, which breaks, and then in ways that do not.
//
//    this_coro_executor           frames from new_delete_resource(): heap-use-after-free in ASan,
//                                 and nothing to notice without it
//    this_coro_executor pooled    the context's frame allocator: the freed frame is written over,
//                                 so it crashes, and ASan sees a bad pointer, but not why
//
// The numbers are the order that structured concurrency gives, which is 0, 1, 2, 3: the work is
// through before the coroutine that started it is. The case that breaks comes last, as the program
// may end there.
//
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/ex/this_coro.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/capy/when_any.hpp>

#include <boost/corosio/delay.hpp>
#include <boost/corosio/io_context.hpp>

#include <chrono>
#include <coroutine>
#include <iostream>
#include <memory_resource>
#include <stop_token>
#include <string_view>
#include <tuple>

namespace capy = boost::capy;
namespace corosio = boost::corosio;

// =================================================================================================

//
// The work, which takes until it is stopped. It yields a result for when_any(), which goes by the
// error in it.
//
static capy::task<capy::results<>> test(char instance)
{
   std::ignore = co_await corosio::delay(std::chrono::hours(1));
   auto token = co_await capy::this_coro::stop_token;
   if (token.stop_requested())
      std::cout << "1 stop requested";
   else
      std::cout << "1 finished";
   std::cout << " (" << instance << ")\n";
   co_return {};
}

// =================================================================================================

//
// The work completes after the coroutine does, on an executor_ref into a frame that is gone.
//
static capy::task<void> fails(char instance)
{
   auto executor(co_await capy::this_coro::executor);

   std::cout << "0 running " << instance << "\n";

   std::stop_source stop;
   capy::run_async(executor, stop.get_token())(test(instance));
   std::cout << "0 requesting stop (" << instance << ")\n";
   stop.request_stop();
   co_return;
}

// =================================================================================================

//
// The executor itself instead of the reference to it, which takes knowing its type. That makes it
// safe, but no more structured: the work still completes after the coroutine, 2 before 1.
//
static capy::task<void> works_by_copying_executor_but_has_wrong_order(char instance)
{
   auto executor_ref = co_await capy::this_coro::executor;
   capy::any_executor executor = *executor_ref.target<corosio::io_context::executor_type>();

   std::cout << "0 running " << instance << "\n";

   std::stop_source stop;
   capy::run_async(executor, stop.get_token())(test(instance));
   std::cout << "0 requesting stop (" << instance << ")\n";
   stop.request_stop();
   co_return;
}

// =================================================================================================

//
// Goes to the back of the queue.
//
namespace
{
struct yield
{
   bool await_ready() const noexcept { return false; }
   std::coroutine_handle<> await_suspend(std::coroutine_handle<> h,
                                         const boost::capy::await_context* env)
   {
      env->executor.post(env->park(h));
      return std::noop_coroutine();
   }
   void await_resume() const noexcept {}
};
} // namespace

// -------------------------------------------------------------------------------------------------

//
// Lets the work complete first. That is no join: it does because stopping it has put it into the
// queue already, and because it is through in one step from there.
//
static capy::task<void> works_by_yield(char instance)
{
   auto executor(co_await capy::this_coro::executor);

   std::cout << "0 running " << instance << "\n";

   std::stop_source stop;
   capy::run_async(executor, stop.get_token())(test(instance));
   std::cout << "0 requesting stop (" << instance << ")\n";
   stop.request_stop();
   co_await yield();
   co_return;
}

// =================================================================================================

//
// The way to do it. when_any() runs both as its children, has the first to be through without an
// error stop the other, and is not through itself before the two of them are.
//
static capy::task<capy::results<>> stopper(char instance)
{
   std::cout << "0 requesting stop (" << instance << ")\n";
   co_return {};
}

static capy::task<void> works_by_combinator(char instance)
{
   std::cout << "0 running " << instance << "\n";

   const auto winner = co_await capy::when_any(stopper(instance), test(instance));
   std::cout << "1 joined (" << instance << "): " << winner.index() << "\n";
}

// =================================================================================================

static void run(std::string_view name, capy::task<void> (*coroutine)(char), bool pooled)
{
   std::cout << "--- " << name << "\n";

   corosio::io_context context;
   auto* mr = pooled ? context.get_frame_allocator() : std::pmr::new_delete_resource();

   for (const char instance : {'A', 'B'})
      capy::run_async(context.get_executor(), mr, [instance]() { //
         std::cout << "2 coro done (" << instance << ")\n";
      })(coroutine(instance));

   context.run();
   std::cout << "3 done\n";
}

int main(int argc, char* argv[])
{
   const bool pooled = argc > 1 && std::string_view(argv[1]) == "pooled";

   std::cout << std::unitbuf; // ASan does not flush it

   run("works_by_copying_executor", works_by_copying_executor_but_has_wrong_order, pooled);
   run("works_by_yield", works_by_yield, pooled);
   run("works_by_combinator", works_by_combinator, pooled);
   run("fails", fails, pooled);
}

// =================================================================================================
