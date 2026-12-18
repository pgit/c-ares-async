// Copyright (c) 2026 Vinnie Falco (vinnie.falco@gmail.com)
// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// An executor of Asio's, as one of Capy's: what runs a Capy task on an Asio context. After
// nativepg's asio_executor.hpp, https://github.com/anarthal/nativepg/pull/157.
//
#pragma once

#include <c_ares_async/runtime.hpp>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/execution/context.hpp>
#include <boost/asio/execution/outstanding_work.hpp>
#include <boost/asio/execution_context.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/prefer.hpp>
#include <boost/asio/query.hpp>
#include <boost/capy/ex/coro_chain.hpp>
#include <boost/capy/ex/execution_context.hpp>
#include <boost/capy/ex/work.hpp>

#include <coroutine>
#include <cstddef>
#include <mutex>
#include <optional>
#include <utility>

namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
{

namespace detail
{

//
// The Capy side of an Asio context, which is there once for each: a service of Asio's, and so shut
// down and destroyed along with the context.
//
// It counts work, too. Capy has on_work_started() and on_work_finished(), where an any_io_executor
// has only an executor whose copies are the work. So there is one of those while the count is not
// zero. Which of the context's executors it is made from makes no difference: all that it does is
// keep the context from running out of work.
//
class asio_context_service final : public boost::asio::execution_context::service,
                                   public boost::capy::execution_context
{
public:
   static inline boost::asio::execution_context::id id{};

   explicit asio_context_service(boost::asio::execution_context& context)
      : boost::asio::execution_context::service(context), boost::capy::execution_context(this)
   {
   }

   asio_context_service(const asio_context_service&) = delete;
   asio_context_service& operator=(const asio_context_service&) = delete;

   void work_started(const boost::asio::any_io_executor& executor)
   {
      const std::lock_guard lock(m_mutex);
      if (m_count++ == 0 && !m_shut_down)
         m_work.emplace(
            boost::asio::prefer(executor, boost::asio::execution::outstanding_work.tracked));
   }

   void work_finished() noexcept
   {
      std::optional<boost::asio::any_io_executor> released; // without holding the lock
      const std::lock_guard lock(m_mutex);
      if (--m_count == 0)
         released.swap(m_work);
   }

private:
   //
   // The scheduler, which the work refers to, is there until every service is shut down, but not
   // necessarily until this one is destroyed.
   //
   void shutdown() override
   {
      boost::capy::execution_context::shutdown();

      std::optional<boost::asio::any_io_executor> released;
      const std::lock_guard lock(m_mutex);
      m_shut_down = true;
      released.swap(m_work);
   }

   std::mutex m_mutex;
   std::size_t m_count = 0;
   bool m_shut_down = false;
   std::optional<boost::asio::any_io_executor> m_work;
};

} // namespace detail

/** An executor of Asio's that Capy can run its tasks on.

    It takes whatever `boost::asio::any_io_executor` does, strands among
    them. The context has to be there for as long as it is used.
 */
class asio_executor
{
public:
   explicit asio_executor(boost::asio::any_io_executor executor)
      : m_executor(std::move(executor)),
        m_context(&boost::asio::use_service<detail::asio_context_service>(
           boost::asio::query(m_executor, boost::asio::execution::context)))
   {
   }

   /** The executor that this was made from. */
   const boost::asio::any_io_executor& inner() const noexcept { return m_executor; }

   bool operator==(const asio_executor& other) const noexcept
   {
      return m_executor == other.m_executor;
   }

   boost::capy::execution_context& context() const noexcept { return *m_context; }

   void on_work_started() const noexcept { m_context->work_started(m_executor); }
   void on_work_finished() const noexcept { m_context->work_finished(); }

   //
   // Resuming right away saves a trip through the queue, but takes knowing that this is the place
   // for it, which any_io_executor cannot say. An io_context's own executor can, and that is the
   // common case. On any other, a strand's among them, it goes through the queue.
   //
   std::coroutine_handle<> dispatch(boost::capy::coro_chain&& chain) const
   {
      const auto* executor = m_executor.target<boost::asio::io_context::executor_type>();
      if (executor && executor->running_in_this_thread())
         return chain.release_handle();

      post(std::move(chain));
      return std::noop_coroutine();
   }

   //
   // Capy takes an exception to mean that 'work' is still the caller's. Where Asio has taken it and
   // failed after that, it is gone, and has unwound whatever was waiting for it.
   //
   void post(boost::capy::work_item&& work) const
   {
      try
      {
         boost::asio::post(m_executor, std::move(work));
      }
      catch (...)
      {
         if (work)
            throw;
      }
   }

private:
   boost::asio::any_io_executor m_executor;
   detail::asio_context_service* m_context;
};

} // namespace c_ares_async::inline C_ARES_ASYNC_RUNTIME
