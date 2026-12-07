cmake_minimum_required(VERSION 3.20)

project(access CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Threads REQUIRED)
find_path(QTHREAD_INCLUDE_DIR qthread/qthread.h REQUIRED)
find_library(QTHREAD_LIBRARY qthread REQUIRED)

# one executable per app and strategy: APP_STRATEGY
function(access_app app strategy)
  set(target ${app}_${strategy})
  string(TOUPPER ${strategy} upper)
  add_executable(${target} apps/${app}.cc)
  target_compile_definitions(${target} PRIVATE ACCESS_${upper})
  target_compile_options(${target} PRIVATE -march=native -Wall -Wextra)
  target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${QTHREAD_INCLUDE_DIR})
  target_link_libraries(${target} PRIVATE ${QTHREAD_LIBRARY} Threads::Threads)
endfunction()

access_app(bfs local)
