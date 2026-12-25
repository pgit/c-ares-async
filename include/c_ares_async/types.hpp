// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The vocabulary the interface of the library is written in: coroutines of Capy's, with the
// addresses of Corosio's. Which event loop they run on is not decided here, but by the backend
// that a resolver is made with, see io_backend.hpp.
//
#pragma once

#include <boost/capy/error.hpp>
#include <boost/capy/ex/any_executor.hpp>
#include <boost/capy/results.hpp>
#include <boost/capy/task.hpp>
#include <boost/corosio/endpoint.hpp>
#include <boost/corosio/ip_address.hpp>

#include <system_error>

namespace c_ares_async
{

/** A coroutine: `boost::capy::task<T>`. */
template <typename T = void>
using Task = boost::capy::task<T>;

/** The type of the executor a @ref resolver runs on:
    `boost::capy::any_executor`.
 */
using Executor = boost::capy::any_executor;

/** An IP address: `boost::corosio::ip_address`. */
using IpAddress = boost::corosio::ip_address;

/** An address and a port: `boost::corosio::endpoint`, which serves TCP and
    UDP alike. What a lookup comes back with.
 */
using TcpEndpoint = boost::corosio::endpoint;

/** What went wrong: `std::error_code`. */
using error_code = std::error_code;

/** What an operation yields: its error first, then what it has to report
    besides, which `auto [ec, endpoints] = co_await resolver.resolve(...)`
    takes apart. It is `boost::capy::results`, a `std::tuple` with the
    @ref error_code first.
 */
template <typename... Ts>
using results = boost::capy::results<Ts...>;

/** An operation, as the coroutine that yields its @ref results --
    `IoTask<results_type>` is `Task<results<results_type>>`.
 */
template <typename... Ts>
using IoTask = Task<results<Ts...>>;

/** The base of an error category: `std::error_category`, which
    @ref ares_category derives from.
 */
using error_category = std::error_category;

/** Portable error conditions: `std::errc`. */
using errc = std::errc;

/** The error codes that are part of the interface, besides those of
    @ref ares_category.
 */
namespace errors
{

/** An operation that was cancelled, or whose resolver went away:
    `boost::capy::error::canceled`, which compares equal to
    `errc::operation_canceled`.

    @hideinitializer
 */
inline const error_code canceled = boost::capy::error::canceled;

} // namespace errors

/** What an @ref error_code is thrown as: `std::system_error`. */
using system_error = std::system_error;

} // namespace c_ares_async
