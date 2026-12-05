cmake_minimum_required(VERSION 3.16.0)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(tunebot)

# The concrete app (gateway or sensor-node) is selected in src/CMakeLists.txt
# through TUNEBOT_APP, which platformio.ini passes per environment.
