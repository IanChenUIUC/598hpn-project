cmake_minimum_required(VERSION 3.20)

project(access CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)
find_path(QTHREAD_INCLUDE_DIR qthread/qthread.h REQUIRED)
find_library(QTHREAD_LIBRARY qthread REQUIRED)
find_package(MPI REQUIRED COMPONENTS CXX)
find_package(spdlog REQUIRED)
find_path(YGM_INCLUDE_DIR ygm/comm.hpp PATHS /opt/ygm/include REQUIRED)
find_path(UCX_INCLUDE_DIR ucp/api/ucp.h REQUIRED)
find_library(UCP_LIBRARY ucp REQUIRED)
find_library(UCS_LIBRARY ucs REQUIRED)

# one executable per app and strategy: APP_STRATEGY
function(access_app app strategy)
  set(target ${app}_${strategy})
  string(TOUPPER ${strategy} upper)
  add_executable(${target} apps/${app}.cc)
  target_compile_definitions(${target} PRIVATE ACCESS_${upper})
  target_compile_options(${target} PRIVATE -march=native -Wall -Wextra)
  target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${QTHREAD_INCLUDE_DIR})
  # every strategy's include paths on every target, so clangd parses any strategy header
  target_include_directories(${target} SYSTEM PRIVATE ${YGM_INCLUDE_DIR} ${UCX_INCLUDE_DIR}
                             ${MPI_CXX_INCLUDE_DIRS})
  target_link_libraries(${target} PRIVATE ${QTHREAD_LIBRARY} Threads::Threads)
  if(strategy STREQUAL "delegation")
    target_link_libraries(${target} PRIVATE MPI::MPI_CXX spdlog::spdlog)
  elseif(strategy STREQUAL "direct")
    target_link_libraries(${target} PRIVATE MPI::MPI_CXX ${UCP_LIBRARY} ${UCS_LIBRARY})
  endif()
endfunction()

foreach(strategy local delegation direct)
  access_app(bfs ${strategy})
  access_app(cas_check ${strategy})
  access_app(cc ${strategy})
  access_app(pagerank ${strategy})
endforeach()
