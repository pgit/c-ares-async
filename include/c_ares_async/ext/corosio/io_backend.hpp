// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop of Corosio, as a backend for the resolver. See c_ares_async/io_backend.hpp.
//
#pragma once

#include <c_ares_async/corosio/event_loop.hpp>
#include <c_ares_async/io_backend.hpp>

#include <boost/corosio/delay.hpp>

#include <chrono>
#include <memory>
#include <utility>

namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
{

namespace detail
{

class corosio_descriptor final : public io_descriptor
{
public:
   corosio_descriptor(const Executor& executor, int fd) : m_descriptor(executor, fd) {}

   Task<error_code> wait(wait_type type) override { return m_descriptor.wait(type); }
   void detach() override { m_descriptor.detach(); }
   bool is_open() const noexcept override { return m_descriptor.is_open(); }

private:
   Descriptor m_descriptor;
};

class corosio_backend final : public io_backend
{
public:
   explicit corosio_backend(Executor executor) : m_executor(std::move(executor)) {}

   Executor get_executor() const override { return m_executor; }

   std::unique_ptr<io_descriptor> make_descriptor(int fd) override
   {
      return std::make_unique<corosio_descriptor>(m_executor, fd);
   }

   IoTask<> delay(std::chrono::steady_clock::duration duration) override { return wait(duration); }

private:
   static IoTask<> wait(std::chrono::steady_clock::duration duration)
   {
      co_return co_await boost::corosio::delay(duration);
   }

   Executor m_executor;
};

} // namespace detail

/** Has a @ref resolver wait on the sockets and timers of Corosio.

    @param executor One of a `boost::corosio::io_context`, or a strand on it.
 */
inline std::unique_ptr<io_backend> make_corosio_backend(Executor executor)
{
   return std::make_unique<detail::corosio_backend>(std::move(executor));
}

} // namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
