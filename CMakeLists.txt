cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
set(PROJECT_VER "1.2.1")                 # shown in About and sent to the phone (Device Information); change it for every build you want to tell apart
project(esp32p4_mipi_test)
