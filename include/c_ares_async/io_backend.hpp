// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop, as the resolver sees it: an interface of two functions, with an implementation
// for each event loop. The resolver itself is written once, in coroutines of Capy's and with the
// types of Corosio's, and which sockets and timers it ends up waiting on is up to the backend it is
// made with.
//
//    ext/corosio/io_backend.hpp   make_corosio_backend(), on a corosio::io_context
//    ext/asio/io_backend.hpp      make_asio_backend(), on any executor of Asio's
//
// This is the io_backend of nativepg (https://github.com/anarthal/nativepg/pull/157), cut to what
// c-ares needs. There, a backend makes transports, which connect, read and write. Here it does not,
// as c-ares opens its sockets and does the I/O on them itself, TLS included: all that is asked of
// the event loop is when one of them is ready, and when a timeout has passed.
//
#pragma once

#include <c_ares_async/types.hpp>

#include <chrono>
#include <memory>

namespace c_ares_async
{

/** What readiness to wait for. */
enum class wait_type
{
   read, ///< There is something to read, or the end of it
   write ///< There is room to write
};

/** A file descriptor that is waited on, and owned by somebody else. */
class io_descriptor
{
public:
   /** Detaches the descriptor, if it is not yet. */
   virtual ~io_descriptor() = default;

   /** Waits until the descriptor is ready for `type`.

       The stop token of the coroutine that awaits it cancels the wait, and
       so does @ref detach() -- it yields @ref errors::canceled then. A
       descriptor that has failed is ready, as its owner is to find out why.

       The task does not refer to this object, which may go while the task is
       there, started or not.

       @param type Which readiness.

       @return No error, or why it could not be waited for.
    */
   virtual Task<error_code> wait(wait_type type) = 0;

   /** Cancels what is pending and lets go of the descriptor, without
       closing it.
    */
   virtual void detach() = 0;

   /** Whether it has not been detached yet.

       @return False once it has been.
    */
   virtual bool is_open() const noexcept = 0;
};

/** The event loop that a @ref resolver runs on. */
class io_backend
{
public:
   /** Goes after everything that was made with it. */
   virtual ~io_backend() = default;

   /** The executor that everything runs on, as Capy sees it.

       @return The executor.
    */
   virtual Executor get_executor() const = 0;

   /** Has `fd` watched, without taking ownership of it. Throws where that
       is not possible.

       @param fd The file descriptor.

       @return What to wait on it with.
    */
   virtual std::unique_ptr<io_descriptor> make_descriptor(int fd) = 0;

   /** Waits for `duration`, or until the stop token is triggered, which
       yields @ref errors::canceled.

       The task does not refer to this object.

       @param duration How long.

       @return No error, once it has passed.
    */
   virtual IoTask<> delay(std::chrono::steady_clock::duration duration) = 0;
};

} // namespace c_ares_async
