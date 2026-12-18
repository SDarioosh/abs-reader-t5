# abs-reader-t5: Audiobookshelf ebook reader for the LilyGO T5 E-Paper Pro (ESP32-S3).
#   idf.py build        (ESP-IDF >= 5.4, tested with v5.5.2)
cmake_minimum_required(VERSION 3.16)

# The firmware's version (Status screen, updates over Wi-Fi): raise it for each release.
set(PROJECT_VER "0.2.1")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(abs_reader_t5)
