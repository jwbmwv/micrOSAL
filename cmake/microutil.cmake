# SPDX-FileCopyrightText: 2026 James Baldwin
# SPDX-License-Identifier: Apache-2.0

if(NOT TARGET micro::core)
    find_package(microUtil 1.0.0 CONFIG REQUIRED)
endif()

# A parent may provide microUtil without exporting it alongside micrOSAL.
target_link_libraries(microsal PUBLIC
    "$<BUILD_INTERFACE:micro::core>"
    "$<INSTALL_INTERFACE:$<1:micro::core>>"
)
