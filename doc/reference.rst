API reference
=============

Made from the comments in the public headers. :doc:`programmers-guide` is the place to start, and
says how these go together.

Everything is in the namespace ``c_ares_async``, and everything but what is for Asio comes with one
include:

.. code-block:: cpp

   #include <c_ares_async.hpp>

Resolver
--------

.. code-block:: cpp

   #include <c_ares_async/resolver.hpp>

.. doxygenclass:: c_ares_async::resolver
   :members:

HTTPS records
-------------

.. code-block:: cpp

   #include <c_ares_async/https_record.hpp>

.. doxygenstruct:: c_ares_async::https_record
   :members:

DNS over TLS
------------

.. code-block:: cpp

   #include <c_ares_async/tls_options.hpp>

.. doxygenstruct:: c_ares_async::tls_options
   :members:

.. doxygenenum:: c_ares_async::http_version

Logging
-------

.. code-block:: cpp

   #include <c_ares_async/logging.hpp>

.. doxygenenum:: c_ares_async::log_level

.. doxygentypedef:: c_ares_async::log_function

Errors
------

.. code-block:: cpp

   #include <c_ares_async/error.hpp>

.. doxygenfunction:: c_ares_async::ares_category

.. doxygenfunction:: c_ares_async::make_ares_error

The event loop
--------------

.. code-block:: cpp

   #include <c_ares_async/io_backend.hpp>
   #include <c_ares_async/ext/corosio/io_backend.hpp>
   #include <c_ares_async/ext/asio/io_backend.hpp>

.. doxygenclass:: c_ares_async::io_backend
   :members:

.. doxygenclass:: c_ares_async::io_descriptor
   :members:

.. doxygenenum:: c_ares_async::wait_type

.. doxygenfunction:: c_ares_async::make_corosio_backend

.. doxygenfunction:: c_ares_async::make_asio_backend

From Asio
---------

.. code-block:: cpp

   #include <c_ares_async/ext/asio/capy_spawn.hpp>

.. doxygenfunction:: c_ares_async::capy_spawn

.. _types:

Types
-----

.. code-block:: cpp

   #include <c_ares_async/types.hpp>

What the interface is written in.

.. doxygentypedef:: c_ares_async::Task

.. doxygentypedef:: c_ares_async::Executor

.. doxygentypedef:: c_ares_async::IpAddress

.. doxygentypedef:: c_ares_async::TcpEndpoint

.. doxygentypedef:: c_ares_async::error_code

.. doxygentypedef:: c_ares_async::results

.. doxygentypedef:: c_ares_async::IoTask

.. doxygentypedef:: c_ares_async::error_category

.. doxygentypedef:: c_ares_async::system_error

.. doxygenvariable:: c_ares_async::errors::canceled
