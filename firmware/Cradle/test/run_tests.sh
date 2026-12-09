#!/bin/sh
# Host unit tests for the hardware-free Cradle logic. Run from anywhere.
set -e
cd "$(dirname "$0")"
mkdir -p build
g++ -std=c++17 -Wall -Wextra -Werror -I.. -o build/tests.exe \
  ../cradle_logic.cpp $( [ -f ../alarm_proto.cpp ] && echo ../alarm_proto.cpp ) test_*.cpp
./build/tests.exe
