// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// use_capy, a completion token that makes an awaitable of Capy's out of an operation of Asio's:
//
//    auto [ec] = co_await timer.async_wait(use_capy);
//
// After nativepg's use_capy.hpp, https://github.com/anarthal/nativepg/pull/157, which is after the
// example of Capy.
//
#pragma once

#include <c_ares_async/runtime.hpp>

#include <boost/asio/async_result.hpp>
#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/deferred.hpp>
#include <boost/asio/error.hpp>
#include <boost/capy/ex/await_context.hpp>
#include <boost/capy/results.hpp>
#include <boost/system/error_code.hpp>

#include <coroutine>
#include <optional>
#include <stop_token>
#include <tuple>
#include <type_traits>
#include <utility>

namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME::detail
{

//
// A stop request, as a cancellation of Asio's. A cancellation signal is for one thread at a time,
// and here that is the strand of the operation: whatever requests the stop has to be on it.
//
struct asio_cancellation
{
   struct emit
   {
      boost::asio::cancellation_signal& signal;
      void operator()() const noexcept { signal.emit(boost::asio::cancellation_type::terminal); }
   };

   explicit asio_cancellation(const std::stop_token& token) : on_stop(token, emit{signal}) {}

   boost::asio::cancellation_signal signal;
   std::stop_callback<emit> on_stop; // goes first, so that the signal is there while it runs
};

//
// The operation 'Op', which is a deferred one, with the completion signature
// void(boost::system::error_code, Ts...).
//
template <typename Op, typename... Ts>
class asio_awaitable
{
public:
   explicit asio_awaitable(Op op) : m_op(std::move(op)) {}

   //
   // Only ever moved before it is awaited, when there is nothing but the operation.
   //
   asio_awaitable(asio_awaitable&& other) noexcept : m_op(std::move(other.m_op)) {}

   bool await_ready() const noexcept { return false; }

   std::coroutine_handle<> await_suspend(std::coroutine_handle<> h,
                                         const boost::capy::await_context* env)
   {
      //
      // A cancellation that comes before the operation is lost on Asio.
      //
      if (env->stop_token.stop_requested())
      {
         std::get<0>(m_result) = errors::canceled;
         return h;
      }

      m_cancellation.emplace(env->stop_token);

      //
      // Posted to the executor of the coroutine, as the handler runs on that of the I/O object. A
      // handler that Asio destroys without running it, as the context does when it goes, unwinds
      // the coroutine.
      //
      auto handler = [this, executor = env->executor,
                      chain = env->park(h)](boost::system::error_code ec, Ts... values) mutable {
         m_result = {ec == boost::asio::error::operation_aborted ? errors::canceled : error_code(ec),
                     std::move(values)...};
         executor.post(std::move(chain));
      };

      try
      {
         std::move(m_op)(
            boost::asio::bind_cancellation_slot(m_cancellation->signal.slot(), std::move(handler)));
      }
      catch (...)
      {
         // The handler is gone, and has the coroutine unwound: there is nobody to tell.
      }
      return std::noop_coroutine();
   }

   results<Ts...> await_resume()
   {
      m_cancellation.reset();
      return std::move(m_result);
   }

private:
   Op m_op;
   results<Ts...> m_result;
   std::optional<asio_cancellation> m_cancellation;
};

struct use_capy_t
{
};

inline constexpr use_capy_t use_capy;

} // namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME::detail

template <typename... Ts>
class boost::asio::async_result<c_ares_async::C_ARES_ASYNC_RUNTIME::detail::use_capy_t,
                                void(boost::system::error_code, Ts...)>
{
public:
   template <typename Initiation, typename... Args>
   static auto initiate(Initiation&& initiation, c_ares_async::detail::use_capy_t, Args&&... args)
   {
      auto op = async_initiate<const deferred_t&, void(boost::system::error_code, Ts...)>(
         std::forward<Initiation>(initiation), deferred, std::forward<Args>(args)...);
      return c_ares_async::detail::asio_awaitable<decltype(op), std::decay_t<Ts>...>(std::move(op));
   }
};
