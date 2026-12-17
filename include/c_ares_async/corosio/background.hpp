// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// A task that runs in the background, and is joined before what it belongs to goes. Corosio only.
//
// An object that has work of its own to do -- the resolver waits for its sockets and timeouts --
// does it in a run() that its user awaits, next to the work that needs it, under when_any: that
// way nothing of it outlives the coroutine that the object is part of. Where there is no such
// coroutine to put it in, the object offers launch() and join() as well, and this is what they
// are: run() started on its own, with a stop source of its own, and an event that is set once it
// is through, which join() waits for.
//
//    object.launch();          // Background::launch(executor, object.run())
//    ...                       // the work, which run() is running next to
//    co_await object.join();   // request_stop(), then Background::join()
//
// The event is set from the task's executor, and join() waits for it there as well: an
// async_event is meant for one executor, and it is the one whose strand the object lives on.
// join() itself is not stopped by the stop token of its caller, as what it waits for is the end of
// what has been stopped -- the way when_any waits for the branches it has stopped.
//
// Destroying one that is launched and not joined ends the program, as destroying a joinable
// std::thread does. The task still refers to what it belongs to, which is going away, and a
// destructor has no way to wait for it. An exception would let the program go on, with the task
// pointing into an object that is gone.
//
#pragma once

#include <c_ares_async/corosio/runtime.hpp>

#include <boost/capy/ex/async_event.hpp>
#include <boost/capy/ex/run.hpp>
#include <boost/capy/ex/run_async.hpp>

#include <exception>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <tuple>
#include <utility>

namespace c_ares_async::inline corosio::detail
{

class Background
{
public:
   Background() = default;
   Background(const Background&) = delete;
   Background& operator=(const Background&) = delete;

   ~Background()
   {
      if (joinable())
         std::terminate();
   }

   //
   // Whether a task has been launched, and not joined yet.
   //
   bool joinable() const noexcept { return m_state != nullptr; }

   //
   // Starts 'task' on 'executor', which has to be there until it is joined. One at a time:
   // std::logic_error where there is one already.
   //
   void launch(Executor executor, IoTask<> task)
   {
      if (joinable())
         throw std::logic_error("launched already, and not joined");

      auto state = std::make_shared<State>(std::move(executor));
      boost::capy::run_async(
         state->executor, state->stop.get_token(),
         [state](results<>) noexcept { state->done.set(); },
         [state](std::exception_ptr failed) noexcept {
            state->failed = failed;
            state->done.set();
         })(std::move(task));

      m_state = std::move(state);
   }

   //
   // Triggers the stop token of the task.
   //
   void request_stop() noexcept
   {
      if (m_state)
         m_state->stop.request_stop();
   }

   //
   // Waits until the task is through, and rethrows what it threw, if anything. Nothing to wait
   // for where none is launched.
   //
   Task<void> join()
   {
      if (!m_state)
         co_return;

      const auto state = m_state;
      std::ignore = co_await boost::capy::run(state->executor, std::stop_token())(wait(state));

      if (m_state == state)
         m_state.reset();

      if (state->failed)
         std::rethrow_exception(state->failed);
   }

private:
   //
   // Shared with the handlers of the task, which set the event after the joiner may have gone.
   //
   struct State
   {
      explicit State(Executor executor) : executor(std::move(executor)) {}

      Executor executor;
      std::stop_source stop;
      boost::capy::async_event done;
      std::exception_ptr failed;
   };

   static IoTask<> wait(std::shared_ptr<State> state) { co_return co_await state->done.wait(); }

   std::shared_ptr<State> m_state;
};

} // namespace c_ares_async::inline corosio::detail
