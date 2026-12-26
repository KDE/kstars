# pybind11 needs the Development.Module component, which other folders do not look for
find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)
find_package(pybind11 REQUIRED)

# Include KStars Headers
include_directories(
    ${kstars_SOURCE_DIR}/kstars/tools
    ${kstars_SOURCE_DIR}/kstars/skyobjects
    ${kstars_SOURCE_DIR}/kstars/skycomponents
    ${kstars_SOURCE_DIR}/kstars/auxiliary
    ${kstars_SOURCE_DIR}/kstars/time
    ${kstars_SOURCE_DIR}/kstars/catalogsdb
    )

# Set libraries to link against
SET(PY_LIBRARIES
  htmesh
  KStarsLib
  Qt::Sql
  Qt::Core
  )

# remove --no-undefined because that does not make sense here
# gc-sections to remove bloat
string(REPLACE "-Wl,--no-undefined" "-Wl,--gc-sections" CMAKE_MODULE_LINKER_FLAGS ${CMAKE_MODULE_LINKER_FLAGS})
string(REPLACE "-fPIE " "" CMAKE_CXX_FLAGS ${CMAKE_CXX_FLAGS})

pybind11_add_module(pykstars MODULE src/pykstars.cpp)
TARGET_LINK_LIBRARIES(pykstars PRIVATE ${PY_LIBRARIES})

# Python type stubs, only useful to IDEs and type checkers
find_program(STUBGEN_EXECUTABLE stubgen)
if (STUBGEN_EXECUTABLE)
    add_custom_command(TARGET pykstars
                       POST_BUILD
                       COMMAND ${STUBGEN_EXECUTABLE} -o stubs -p pykstars
                       COMMAND find -name "*.pyi" | xargs -I {} bash -c 'echo QString = str >> {}')
endif ()
