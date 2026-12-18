// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop of Asio, as a backend for the resolver. See c_ares_async/io_backend.hpp.
//
#pragma once

#include <c_ares_async/ext/asio/executor.hpp>
#include <c_ares_async/ext/asio/use_capy.hpp>
#include <c_ares_async/io_backend.hpp>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/posix/stream_descriptor.hpp>
#include <boost/asio/steady_timer.hpp>

#include <chrono>
#include <memory>
#include <utility>

namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
{

namespace detail
{

//
// Asio takes any file descriptor, whatever the kind of its socket. A wait that is pending keeps it
// alive until it is through: release() cancels it, and it completes later.
//
class asio_descriptor final : public io_descriptor
{
   using descriptor = boost::asio::posix::stream_descriptor;

public:
   asio_descriptor(const boost::asio::any_io_executor& executor, int fd)
      : m_descriptor(std::make_shared<descriptor>(executor, fd))
   {
   }

   ~asio_descriptor() override { asio_descriptor::detach(); }

   asio_descriptor(const asio_descriptor&) = delete;
   asio_descriptor& operator=(const asio_descriptor&) = delete;

   Task<error_code> wait(wait_type type) override { return wait(m_descriptor, type); }

   void detach() override
   {
      if (m_descriptor && m_descriptor->is_open())
         m_descriptor->release();
      m_descriptor.reset();
   }

   bool is_open() const noexcept override { return m_descriptor != nullptr; }

private:
   static Task<error_code> wait(std::shared_ptr<descriptor> descriptor, wait_type type)
   {
      if (!descriptor || !descriptor->is_open())
         co_return errors::canceled; // detached before it started

      const auto what = type == wait_type::read ? descriptor::wait_read : descriptor::wait_write;
      auto [ec] = co_await descriptor->async_wait(what, use_capy);
      co_return ec;
   }

   std::shared_ptr<descriptor> m_descriptor;
};

class asio_backend final : public io_backend
{
public:
   explicit asio_backend(boost::asio::any_io_executor executor) : m_executor(std::move(executor)) {}

   Executor get_executor() const override { return m_executor; }

   std::unique_ptr<io_descriptor> make_descriptor(int fd) override
   {
      return std::make_unique<asio_descriptor>(m_executor.inner(), fd);
   }

   IoTask<> delay(std::chrono::steady_clock::duration duration) override
   {
      return wait(m_executor.inner(), duration);
   }

private:
   static IoTask<> wait(boost::asio::any_io_executor executor,
                        std::chrono::steady_clock::duration duration)
   {
      boost::asio::steady_timer timer(std::move(executor), duration);
      co_return co_await timer.async_wait(use_capy);
   }

   asio_executor m_executor;
};

} // namespace detail

/** Has a @ref resolver wait on the sockets and timers of Asio, so that there
    is no other event loop than that of `executor`.

    @param executor What everything runs on. A strand, where more than one
    thread runs its context.
 */
inline std::unique_ptr<io_backend> make_asio_backend(boost::asio::any_io_executor executor)
{
   return std::make_unique<detail::asio_backend>(std::move(executor));
}

} // namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
