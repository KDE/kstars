# Shared test infrastructure (header-only: kstars_test_macros.h, etc.)
# This must come first so all subdirectories can find the headers.
add_subdirectory(shared)

include_directories(
    ${kstars_SOURCE_DIR}/Tests/shared
    ${kstars_SOURCE_DIR}/kstars/tools
    ${kstars_SOURCE_DIR}/kstars/skyobjects
    ${kstars_SOURCE_DIR}/kstars/skycomponents
    ${kstars_SOURCE_DIR}/kstars/auxiliary
    ${kstars_SOURCE_DIR}/kstars/time
    ${kstars_SOURCE_DIR}/kstars/catalogsdb
    ${kstars_SOURCE_DIR}/datahandlers
    )

# Provide the source tree to the test helpers so they can locate and install runtime data files.
add_compile_definitions(KSTARS_TEST_SOURCEDIR="${kstars_SOURCE_DIR}")
# ... and the build tree, for data files generated at build time (citydb.sqlite)
add_compile_definitions(KSTARS_TEST_BUILDDIR="${kstars_BINARY_DIR}")

if(StellarSolver_FOUND)
include_directories(${STELLARSOLVER_INCLUDE_DIR})
endif(StellarSolver_FOUND)

if(WCSLIB_FOUND)
  include_directories( ${WCSLIB_INCLUDE_DIR} )
endif(WCSLIB_FOUND)

if (NOT BUILD_WITH_QT6)
    FIND_PACKAGE(Qt5Test REQUIRED)
    SET( TEST_LIBRARIES
        Qt5::Core
        Qt5::Test
    )
    SET( TEST_KSLITE_LIBRARIES
        Qt5::Core
        Qt5::Test
    )
else(NOT BUILD_WITH_QT6)
    FIND_PACKAGE(Qt6Test REQUIRED)
    SET( TEST_LIBRARIES
        Qt6::Core
        Qt6::Test
    )
    SET( TEST_KSLITE_LIBRARIES
        Qt6::Core
        Qt6::Test
    )
endif(NOT BUILD_WITH_QT6)

# Building a single test target must also generate those files. The dependency is on the tests, not on KStarsLib,
# so builds without tests are unchanged: a dependency added to an INTERFACE library passes to the targets linking it.
add_library(kstars_test_data INTERFACE)
if(TARGET generate_citydb)
    add_dependencies(kstars_test_data generate_citydb)
endif()

SET( TEST_LIBRARIES
        ${TEST_LIBRARIES}
        htmesh
        ${ZLIB_LIBRARIES}
        KStarsLib
        kstars_test_data
)

SET( TEST_KSLITE_LIBRARIES
        ${TEST_KSLITE_LIBRARIES}
        htmesh
        ${ZLIB_LIBRARIES}
        KStarsLiteLib
)

if(StellarSolver_FOUND)
    SET( TEST_LIBRARIES
            ${TEST_LIBRARIES}
            StellarSolver::stellarsolver
    )
endif(StellarSolver_FOUND)

# testksuserdb (in the auxiliary subdir) transitively includes indicommon.h via
# profileinfo.h -> ksuserdb.h.  That header needs indiversion.h from libindi.
# The ${INDI_INCLUDE_DIR} guard must come *before* add_subdirectory(auxiliary)
# because CMake's include_directories() only applies to targets defined after the call.
IF (INDI_FOUND)
    include_directories(${INDI_INCLUDE_DIR})
    add_subdirectory(indi)
ENDIF(INDI_FOUND)

add_subdirectory(auxiliary)
add_subdirectory(tools)
add_subdirectory(skyobjects)
add_subdirectory(skycomponents)
add_subdirectory(hips)
add_subdirectory(time)
add_subdirectory(projections)

IF (CFITSIO_FOUND)
    add_subdirectory(fitsviewer)
IF (INDI_FOUND)
include_directories(
    ${INDI_INCLUDE_DIR}
    ${kstars_SOURCE_DIR}/kstars/ekos/align
    ${kstars_SOURCE_DIR}/kstars/internalguide
    ${kstars_SOURCE_DIR}/kstars/focus
    ${kstars_SOURCE_DIR}/kstars/scheduler
    )
# ekos/ is the parent for all Ekos module tests (scheduler, capture, focus,
# guide, align, mount, observatory, analyze, auxiliary).
add_subdirectory(ekos)
ENDIF(INDI_FOUND)
ENDIF(CFITSIO_FOUND)

# The UI tests start the whole KStars application and need a display, a D-Bus session and the INDI simulators.
# Turn this off to build only the unit tests, for example in CI.
option(KSTARS_BUILD_UI_TESTS "Build the UI tests in Tests/kstars_ui and Tests/kstars_lite_ui" ON)

IF (UNIX AND NOT APPLE AND CFITSIO_FOUND AND KSTARS_BUILD_UI_TESTS)
    IF (BUILD_KSTARS_LITE)
        add_subdirectory(kstars_lite_ui)
    ENDIF ()
    add_subdirectory(kstars_ui)
ENDIF ()

add_subdirectory(datahandlers)
