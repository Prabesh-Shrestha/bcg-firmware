cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Firmware version comes from version.txt (embedded in the app header and
# compared by the OTA check against the latest GitHub release). Bump it for
# every release, and use the same string as the release tag.
project(shell_ota)
