# SPDX-FileCopyrightText: 2026 Ed Lee
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Fails if one of FILES uses widget code: a header from WIDGET_INCLUDE_DIRS (QtWidgets, KWidgetsAddons), QCustomPlot,
# the generated UI classes, or the KStars main window, sky map or Ekos manager. It reads only the files themselves,
# not the headers they include: the KStars headers they need still bring widget headers in, so the logic is kept
# free of widgets in its own code until those headers are not.
#
# Usage: cmake -DFILES=<file;...> -DWIDGET_INCLUDE_DIRS=<dir;...> -P check_no_widgets.cmake

set(forbidden_includes "qcustomplot\\.h" "ui_[A-Za-z0-9_]*\\.h" "kstars\\.h" "skymap\\.h" "ekos/manager\\.h")
set(forbidden_names "QWidget" "QCustomPlot" "QCP[A-Z][A-Za-z]*" "Ui::" "KStars::Instance" "SkyMap::Instance"
    "Manager::Instance")

set(failures "")
foreach(file IN LISTS FILES)
    file(STRINGS "${file}" lines)
    set(number 0)
    foreach(line IN LISTS lines)
        math(EXPR number "${number} + 1")
        set(found "")
        if(line MATCHES "^[ \t]*#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"]")
            set(header "${CMAKE_MATCH_1}")
            foreach(dir IN LISTS WIDGET_INCLUDE_DIRS)
                if(EXISTS "${dir}/${header}")
                    set(found "includes ${dir}/${header}")
                endif()
            endforeach()
            foreach(pattern IN LISTS forbidden_includes)
                if(header MATCHES "(^|/)${pattern}$")
                    set(found "includes ${header}")
                endif()
            endforeach()
        endif()
        # A name in a // comment is not code
        string(REGEX REPLACE "//.*$" "" code "${line}")
        foreach(pattern IN LISTS forbidden_names)
            if(code MATCHES "(^|[^A-Za-z0-9_])(${pattern})([^A-Za-z0-9_]|$)")
                set(found "uses ${CMAKE_MATCH_2}")
            endif()
        endforeach()
        if(found)
            string(APPEND failures "${file}:${number}: ${found}\n")
        endif()
    endforeach()
endforeach()

if(failures)
    message(FATAL_ERROR "Widget code in the observatory logic:\n${failures}")
endif()
list(LENGTH FILES count)
message(STATUS "No widget code in the ${count} files checked")
