cmake_minimum_required(VERSION 3.20)
set(SRC ${CMAKE_CURRENT_LIST_DIR})

project(io-polling LANGUAGES C)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(UNIX)
  add_library(common OBJECT ${SRC}/common.c)
  target_include_directories(common INTERFACE ${SRC})

  add_executable(select ${SRC}/select_socket.c)
  target_link_libraries(select PRIVATE common)

  add_executable(poll ${SRC}/poll_socket.c)
  target_link_libraries(poll PRIVATE common)

  add_executable(blocking ${SRC}/blocking_socket.c)
  target_link_libraries(blocking PRIVATE common)

  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(epoll ${SRC}/epoll_socket.c)
    target_link_libraries(epoll PRIVATE common)

    # io_uring needs liburing; skip the target when it is not installed
    find_library(LIBURING_LIB uring)
    find_path(LIBURING_INC liburing.h)
    if(LIBURING_LIB AND LIBURING_INC)
      add_executable(iouring ${SRC}/iouring_socket.c)
      target_include_directories(iouring PRIVATE ${LIBURING_INC})
      target_link_libraries(iouring PRIVATE common ${LIBURING_LIB})
    endif()
  endif()

  if(APPLE OR CMAKE_SYSTEM_NAME MATCHES "BSD")
    add_executable(kqueue ${SRC}/kqueue_socket.c)
    target_link_libraries(kqueue PRIVATE common)
  endif()

  find_package(Threads REQUIRED)
  add_executable(client_test ${SRC}/tests/client.c)
  target_link_libraries(client_test PRIVATE common Threads::Threads)
endif()

if(WIN32)
  # iocp_socket.c is self-contained (no common.h, that header is POSIX-only)
  add_executable(iocp ${SRC}/iocp_socket.c)
  target_link_libraries(iocp PRIVATE ws2_32)
endif()
