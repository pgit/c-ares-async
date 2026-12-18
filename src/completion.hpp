// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// How a callback of somebody else's completes a coroutine: initiate() parks the coroutine that
// awaits it and hands out a Completion, and invoking that resumes it. It is what is between the
// callbacks of c-ares and the tasks of the resolver.
//
#pragma once

#include <c_ares_async/types.hpp>

#include <boost/capy/ex/await_context.hpp>

#include <coroutine>
#include <cstddef>
#include <functional>
#include <optional>
#include <stop_token>
#include <type_traits>
#include <utility>

namespace c_ares_async::detail
{

//
// Where a parked operation leaves its result, and how its caller gets resumed. It is part of the
// awaitable that initiate() returns, which lives in the caller's coroutine frame for as long as
// the operation is in progress.
//
template <typename... Args>
struct CompletionState
{
   std::coroutine_handle<> handle;
   const boost::capy::await_context* env = nullptr;
   std::optional<results<Args...>> result;
   std::optional<std::stop_callback<std::function<void()>>> on_stop;
   bool starting = false; // the operation is being started, see Initiation::await_suspend()

   //
   // Never resumes the caller inline: it is posted to the caller's executor, unless the
   // operation completes while it is being started, in which case the caller resumes once that
   // returns.
   //
   // The caller is parked only here, when it is posted, as anyhttp does: a capy::coro_chain that
   // is destroyed unconsumed unwinds the whole chain, which is not what an operation in progress
   // should do to the frame it lives in.
   //
   void complete(error_code ec, Args... args)
   {
      result.emplace(ec, std::move(args)...);
      on_stop.reset();
      if (!starting)
         env->executor.post(env->park(handle));
   }
};

template <typename Signature>
struct CompletionTraits;

template <typename... Args>
struct CompletionTraits<void(error_code, Args...)>
{
   using State = CompletionState<Args...>;
   using Result = results<Args...>;
};

template <typename Signature>
class Completion;

//
// An operation that has been started and not completed yet. Here it refers to the state of the
// awaitable its caller waits on, and invoking it posts the caller's resumption.
//
// One that is destroyed without having been invoked completes as cancelled, so that nobody waits
// for it forever -- which is what a c-ares request whose channel is destroyed comes to.
//
template <typename... Args>
class Completion<void(error_code, Args...)>
{
public:
   using State = CompletionState<Args...>;

   Completion() noexcept = default;
   Completion(std::nullptr_t) noexcept {} // NOLINT(*-explicit-constructor)
   explicit Completion(State* state) noexcept : state_(state) {}
   Completion(Completion&& other) noexcept : state_(std::exchange(other.state_, nullptr)) {}
   Completion& operator=(Completion&& other) noexcept
   {
      if (this != &other)
      {
         abandon();
         state_ = std::exchange(other.state_, nullptr);
      }
      return *this;
   }
   Completion& operator=(std::nullptr_t) noexcept
   {
      abandon();
      return *this;
   }
   ~Completion() { abandon(); }

   explicit operator bool() const noexcept { return state_ != nullptr; }

   void operator()(error_code ec, Args... args) &&
   {
      std::exchange(state_, nullptr)->complete(ec, std::move(args)...);
   }

   State* state() const noexcept { return state_; }

private:
   void abandon() noexcept
   {
      if (state_)
         std::exchange(state_, nullptr)->complete(errors::canceled, Args{}...);
   }

   State* state_ = nullptr;
};

//
// Calls 'on_cancel' when the stop token of whoever waits for the operation is triggered. A stop
// that was requested before the operation started never gets here: initiate() completes such an
// operation as cancelled right away.
//
template <typename Signature, typename F>
void on_cancel(Completion<Signature>& handler, F&& on_cancel)
{
   auto* state = handler.state();
   if (!state || !state->env->stop_token.stop_possible())
      return;
   state->on_stop.emplace(state->env->stop_token,
                          std::function<void()>(std::forward<F>(on_cancel)));
}

template <typename Signature, typename Init>
class Initiation
{
   using Traits = CompletionTraits<Signature>;

public:
   explicit Initiation(Init init) : init_(std::move(init)) {}

   //
   // Capy awaits nothing it cannot move, and moving one of these is only ever done before it is
   // awaited, while its state is still empty: the stop callback in there does not move.
   //
   Initiation(Initiation&& other) noexcept(std::is_nothrow_move_constructible_v<Init>)
      : init_(std::move(other.init_))
   {
   }

   bool await_ready() const noexcept { return false; }

   std::coroutine_handle<> await_suspend(std::coroutine_handle<> h,
                                         const boost::capy::await_context* env)
   {
      state_.handle = h;
      state_.env = env;
      if (env->stop_token.stop_requested())
      {
         canceled(std::type_identity<typename Traits::Result>{});
         return h;
      }

      //
      // An operation that completes while it is being started resumes its caller right away, once
      // the initiation has returned: by then the stack is the caller's own again, with no c-ares
      // call on it.
      //
      state_.starting = true;
      init_(Completion<Signature>(&state_));
      state_.starting = false;
      if (state_.result)
         return h;
      return std::noop_coroutine();
   }

   typename Traits::Result await_resume() { return std::move(*state_.result); }

private:
   template <typename... Args>
   void canceled(std::type_identity<results<Args...>>)
   {
      state_.result.emplace(errors::canceled, Args{}...);
   }

   Init init_;
   typename Traits::State state_;
};

//
// Starts an operation that completes a Completion<Signature>, and waits for it.
//
template <typename Signature, typename Init>
auto initiate(Init&& init)
{
   return Initiation<Signature, std::decay_t<Init>>(std::forward<Init>(init));
}

} // namespace c_ares_async::detail
