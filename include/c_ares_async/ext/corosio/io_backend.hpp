// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop of Corosio, as a backend for the resolver. See c_ares_async/io_backend.hpp.
//
#pragma once

#include <c_ares_async/io_backend.hpp>

#include <memory>

namespace c_ares_async
{

/** Has a @ref resolver wait on the sockets and timers of Corosio.

    It is what the constructor of a resolver that takes an executor uses.

    @param executor One of a `boost::corosio::io_context`, or a strand on it.

    @return The backend.
 */
std::unique_ptr<io_backend> make_corosio_backend(Executor executor);

} // namespace c_ares_async
