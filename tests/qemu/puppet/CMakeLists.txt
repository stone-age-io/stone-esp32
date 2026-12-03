# The puppet: test firmware driven over the serial console by the Go tests in
# tests/qemu. See tests/qemu/README.md for the protocol.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS $ENV{IDF_PATH}/examples/common_components/protocol_examples_common)
set(PROJECT_VER "9.9.9")  # health's version, checked by the tests
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(stone-qemu-puppet)
