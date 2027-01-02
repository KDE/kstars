
SET(KSTARS_UI_TESTS_SRC
    kstars_ui_tests.cpp
    test_kstars_startup.cpp)

include_directories(${CFITSIO_INCLUDE_DIR})

ECM_ADD_APP_ICON(KSTARS_UI_TESTS_SRC ICONS
        ../../kstars/icons/16-apps-kstars.png
        ../../kstars/icons/32-apps-kstars.png
        ../../kstars/icons/48-apps-kstars.png
        ../../kstars/icons/64-apps-kstars.png
        ../../kstars/icons/128-apps-kstars.png
        )

IF(NOT BUILD_WITH_QT6)
QT5_ADD_RESOURCES(KSTARS_UI_TESTS_SRC ../../kstars/data/kstars.qrc)
ELSE()
QT6_ADD_RESOURCES(KSTARS_UI_TESTS_SRC ../../kstars/data/kstars.qrc)
ENDIF()

ecm_qt_declare_logging_category(KSTARS_UI_TESTS_SRC HEADER test_ekos_debug.h IDENTIFIER KSTARS_EKOS_TEST CATEGORY_NAME org.kde.kstars.ekos.test)

IF (INDI_FOUND)

INCLUDE_DIRECTORIES(${INDI_INCLUDE_DIR})
SET(KSTARS_UI_EKOS_SRC ${KSTARS_UI_TESTS_SRC} test_ekos_wizard.cpp)
SET(KSTARS_UI_EKOS_LIBS ${TEST_LIBRARIES} ${CFITSIO_LIBRARIES} ${INDI_CLIENT_LIBRARIES} ${NOVA_LIBRARIES} z)

SET(KSTARS_UI_MOCK_SRC mockmodules.cpp)
IF(NOT BUILD_WITH_QT6)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockFocus.xml mockmodules.h Ekos::MockFocus)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockMount.xml mockmodules.h Ekos::MockMount)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockCapture.xml mockmodules.h Ekos::MockCapture)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockAlign.xml mockmodules.h Ekos::MockAlign)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockGuide.xml mockmodules.h Ekos::MockGuide)
qt5_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.xml mockmodules.h Ekos::MockEkos)
ELSE()
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockFocus.xml mockmodules.h Ekos::MockFocus)
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockMount.xml mockmodules.h Ekos::MockMount)
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockCapture.xml mockmodules.h Ekos::MockCapture)
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockAlign.xml mockmodules.h Ekos::MockAlign)
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.MockGuide.xml mockmodules.h Ekos::MockGuide)
qt6_add_dbus_adaptor(KSTARS_UI_MOCK_SRC org.kde.mockkstars.MockEkos.xml mockmodules.h Ekos::MockEkos)
ENDIF()

# FIXME: this particular test crashes when done on the EGLFS platform
# Disabling until we find the reason, other tests do cover this scenario

# ADD_EXECUTABLE(test_ekos ${KSTARS_UI_EKOS_SRC} test_ekos.cpp)
# TARGET_LINK_LIBRARIES(test_ekos ${KSTARS_UI_EKOS_LIBS})
# ADD_TEST(NAME TestEkosProfiles COMMAND test_ekos)
# SET_TESTS_PROPERTIES( TestEkosProfiles PROPERTIES LABELS "stable;ui")

ADD_EXECUTABLE(test_ekos_simulator ${KSTARS_UI_EKOS_SRC} test_ekos_simulator.cpp test_ekos_helper.cpp)
TARGET_LINK_LIBRARIES(test_ekos_simulator ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosSimulator COMMAND test_ekos_simulator)
SET_TESTS_PROPERTIES( TestEkosSimulator PROPERTIES LABELS "stable;ui")

ADD_EXECUTABLE(test_ekos_focus ${KSTARS_UI_EKOS_SRC} test_ekos_focus.cpp  test_ekos_helper.cpp)
TARGET_LINK_LIBRARIES(test_ekos_focus ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosFocus COMMAND test_ekos_focus)
# A full run takes about 24 minutes. testAutofocusNeverReachesFocus alone takes about 9 minutes and
# waits up to 25 minutes before failing, longer than QTest's default 5 minute limit for one function.
# Stable: five runs in a row with the catalog passed (December 2026).
# Without the GSC star catalog the CCD Simulator draws no stars, and the 9 test functions that need stars skip
# (8 passed, 14 skipped, counting the 5 rows of testStarDetection and testFocusFailure, which always skips).
# CTest counts a run with skips as passed, so on a machine without the catalog this test checks little.
# Set KSTARS_TEST_REQUIRE_GSC=1 to make those functions fail instead, e.g. where the catalog should be installed.
SET_TESTS_PROPERTIES( TestEkosFocus PROPERTIES LABELS "stable;ui" TIMEOUT 3600 ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=1800000" )

ADD_EXECUTABLE(test_ekos_capture ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_capture.cpp)
TARGET_LINK_LIBRARIES(test_ekos_capture ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosCapture COMMAND test_ekos_capture)
SET_TESTS_PROPERTIES( TestEkosCapture PROPERTIES LABELS "stable;ui" TIMEOUT 600)

# Video recordings run in real time, kept apart from TestEkosCapture
ADD_EXECUTABLE(test_ekos_capture_video ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_capture_video.cpp)
TARGET_LINK_LIBRARIES(test_ekos_capture_video ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosCaptureVideo COMMAND test_ekos_capture_video)
SET_TESTS_PROPERTIES( TestEkosCaptureVideo PROPERTIES LABELS "stable;ui" TIMEOUT 600 RESOURCE_LOCK "kstars-ui")

ADD_EXECUTABLE(test_ekos_filterwheel ${KSTARS_UI_EKOS_SRC} test_ekos_filterwheel.cpp test_ekos_helper.cpp)
TARGET_LINK_LIBRARIES(test_ekos_filterwheel ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosFilterWheel COMMAND test_ekos_filterwheel)
SET_TESTS_PROPERTIES( TestEkosFilterWheel PROPERTIES LABELS "stable;ui")

ADD_EXECUTABLE(test_ekos_buildfilteroffsets ${KSTARS_UI_EKOS_SRC} test_ekos_buildfilteroffsets.cpp test_ekos_helper.cpp)
TARGET_LINK_LIBRARIES(test_ekos_buildfilteroffsets ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosBuildFilterOffsets COMMAND test_ekos_buildfilteroffsets)
SET_TESTS_PROPERTIES( TestEkosBuildFilterOffsets PROPERTIES LABELS "ui" TIMEOUT 600)

ADD_EXECUTABLE(test_ekos_capture_count ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_capture_count.cpp)
TARGET_LINK_LIBRARIES(test_ekos_capture_count ${KSTARS_UI_EKOS_LIBS})
# Exculded as this is flakey: December 8, 2022
#ADD_TEST(NAME TestEkosCaptureCount COMMAND test_ekos_capture_count)
#SET_TESTS_PROPERTIES( TestEkosCaptureCount PROPERTIES LABELS "stable;ui" TIMEOUT 1200 )

ADD_EXECUTABLE(test_ekos_capture_workflow ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_capture_workflow.cpp)
TARGET_LINK_LIBRARIES(test_ekos_capture_workflow ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosCaptureWorkflow COMMAND test_ekos_capture_workflow)
# A full run takes about 37 minutes
SET_TESTS_PROPERTIES(TestEkosCaptureWorkflow PROPERTIES LABELS "stable;ui" TIMEOUT 3600 RESOURCE_LOCK "kstars-ui")

ADD_EXECUTABLE(test_ekos_align ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_scheduler_helper.cpp test_ekos_align.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align ${KSTARS_UI_EKOS_LIBS})
ADD_CUSTOM_COMMAND( TARGET test_ekos_align POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/Kocab.fits
            ${CMAKE_CURRENT_BINARY_DIR}/Kocab.fits)

ADD_EXECUTABLE(test_ekos_align_slew ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_align_slew.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align_slew ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosAlignSlew COMMAND test_ekos_align_slew)
SET_TESTS_PROPERTIES( TestEkosAlignSlew PROPERTIES LABELS "ui" TIMEOUT 600 )
# needs astrometry index files covering the simulator FOV, including the 5206 series: the mount model points
# change with the time of day and some sparse fields solve only with it. Unstable until it has passed
# repeatedly: a full run takes about 5 minutes (December 2026)
ADD_TEST(NAME TestEkosAlign COMMAND test_ekos_align)
SET_TESTS_PROPERTIES( TestEkosAlign PROPERTIES LABELS "unstable;astrometry;ui" TIMEOUT 1200 RESOURCE_LOCK "kstars-ui" )

# needs a CCD simulator with SIM_POINTING_OFFSET and astrometry index files covering the simulator FOV
ADD_EXECUTABLE(test_ekos_align_blind ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_align_blind.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align_blind ${KSTARS_UI_EKOS_LIBS})
# excluded to avoid CI timelimit failure, blind solving is slow
# ADD_TEST(NAME TestEkosAlignBlind COMMAND test_ekos_align_blind)
# SET_TESTS_PROPERTIES( TestEkosAlignBlind PROPERTIES LABELS "astrometry;ui" TIMEOUT 1800 )

# needs astrometry index files covering the simulator FOV
ADD_EXECUTABLE(test_ekos_align_diagnosis ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_align_diagnosis.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align_diagnosis ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosAlignDiagnosis COMMAND test_ekos_align_diagnosis)
SET_TESTS_PROPERTIES( TestEkosAlignDiagnosis PROPERTIES LABELS "astrometry;ui" TIMEOUT 900 RESOURCE_LOCK "kstars-ui" )

# needs a CCD simulator with SIM_FIELD_ROTATION and astrometry index files covering the simulator FOV
ADD_EXECUTABLE(test_ekos_fieldderotation_sim ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_fieldderotation_sim.cpp)
TARGET_LINK_LIBRARIES(test_ekos_fieldderotation_sim ${KSTARS_UI_EKOS_LIBS})
# excluded until the INDI simulators with field rotation are released
# ADD_TEST(NAME TestEkosFieldDerotationSim COMMAND test_ekos_fieldderotation_sim)
# SET_TESTS_PROPERTIES( TestEkosFieldDerotationSim PROPERTIES LABELS "astrometry;ui" TIMEOUT 1800 )

# needs a rotator simulator with ROTATOR_LIMITS and astrometry index files covering the simulator FOV
ADD_EXECUTABLE(test_ekos_rotator_loadslew ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_rotator_loadslew.cpp)
TARGET_LINK_LIBRARIES(test_ekos_rotator_loadslew ${KSTARS_UI_EKOS_LIBS})
# excluded until INDI with ROTATOR_LIMITS referenced to the last sync is released
# ADD_TEST(NAME TestEkosRotatorLoadSlew COMMAND test_ekos_rotator_loadslew)
# SET_TESTS_PROPERTIES( TestEkosRotatorLoadSlew PROPERTIES LABELS "astrometry;ui" TIMEOUT 1800 RESOURCE_LOCK "kstars-ui" )

# needs an INDI server on 127.0.0.1 (PAC_TEST_PORT, default 7630) running the telescope, CCD and
# alignment correction simulators, and astrometry index files covering the simulator FOV
ADD_EXECUTABLE(test_ekos_pac_sim ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_pac_sim.cpp)
TARGET_LINK_LIBRARIES(test_ekos_pac_sim ${KSTARS_UI_EKOS_LIBS})

ADD_EXECUTABLE(test_ekos_meridianflip ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_meridianflip_base.cpp test_ekos_meridianflip.cpp)
TARGET_LINK_LIBRARIES(test_ekos_meridianflip ${KSTARS_UI_EKOS_LIBS})
# needs astrometry index files covering the simulator FOV. Unstable until it has passed repeatedly:
# a full run takes about 47 minutes (December 2026), the longest test function about 10 minutes
ADD_TEST(NAME TestEkosMeridianFlip COMMAND test_ekos_meridianflip)
SET_TESTS_PROPERTIES( TestEkosMeridianFlip PROPERTIES LABELS "unstable;astrometry;ui" TIMEOUT 6000
    ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=1200000" RESOURCE_LOCK "kstars-ui" )
ADD_CUSTOM_COMMAND( TARGET test_ekos_meridianflip POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/phd2_Simulators_mf.PHDGuidingV2
            ${CMAKE_CURRENT_BINARY_DIR}/.PHDGuidingV2_mf)

ADD_EXECUTABLE(test_ekos_meridianflip_specials ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp test_ekos_meridianflip_base.cpp test_ekos_meridianflip_specials.cpp)
TARGET_LINK_LIBRARIES(test_ekos_meridianflip_specials ${KSTARS_UI_EKOS_LIBS})
ADD_CUSTOM_COMMAND( TARGET test_ekos_meridianflip_specials POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/phd2_Simulators_mf.PHDGuidingV2
            ${CMAKE_CURRENT_BINARY_DIR}/.PHDGuidingV2_mf)
# needs astrometry index files covering the simulator FOV. Unstable until it has passed repeatedly:
# a full run takes about 44 minutes (December 2026), the longest test function about 6 minutes
ADD_TEST(NAME TestEkosMeridianFlipSpecials COMMAND test_ekos_meridianflip_specials)
SET_TESTS_PROPERTIES( TestEkosMeridianFlipSpecials PROPERTIES LABELS "unstable;astrometry;ui" TIMEOUT 5400
    ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=1200000" RESOURCE_LOCK "kstars-ui" )

ADD_EXECUTABLE( test_ekos_meridianflipstate ${KSTARS_UI_EKOS_SRC}  test_ekos_helper.cpp test_ekos_meridianflipstate.cpp)
TARGET_LINK_LIBRARIES( test_ekos_meridianflipstate ${TEST_LIBRARIES})
ADD_TEST( NAME TestEkosMeridianFlipState COMMAND test_ekos_meridianflipstate )
SET_TESTS_PROPERTIES( TestEkosMeridianFlipState PROPERTIES LABELS "stable;ui" TIMEOUT 120 )

ADD_EXECUTABLE(test_ekos_scheduler ${KSTARS_UI_EKOS_SRC} test_ekos_scheduler.cpp)
TARGET_LINK_LIBRARIES(test_ekos_scheduler ${KSTARS_UI_EKOS_LIBS})
ADD_CUSTOM_COMMAND( TARGET test_ekos_scheduler POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/../ekos/scheduler/1x1s_Lum.esq
            ${CMAKE_CURRENT_BINARY_DIR}/1x1s_Lum.esq)
ADD_CUSTOM_COMMAND( TARGET test_ekos_scheduler POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/../ekos/scheduler/1x1s_RGBLumRGB.esq
            ${CMAKE_CURRENT_BINARY_DIR}/1x1s_RGBLumRGB.esq)
ADD_TEST(NAME TestEkosScheduler COMMAND test_ekos_scheduler)
SET_TESTS_PROPERTIES( TestEkosScheduler PROPERTIES LABELS "stable;ui" TIMEOUT 120 )

ADD_EXECUTABLE(test_ekos_scheduler_ops ${KSTARS_UI_EKOS_SRC} ${KSTARS_UI_MOCK_SRC} test_ekos_helper.cpp test_ekos_scheduler_helper.cpp test_ekos_scheduler_ops.cpp)
TARGET_LINK_LIBRARIES(test_ekos_scheduler_ops ${KSTARS_UI_EKOS_LIBS})
ADD_CUSTOM_COMMAND( TARGET test_ekos_scheduler_ops POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.MockAlign.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.MockCapture.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.MockFocus.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.MockGuide.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/org.kde.mockkstars.MockEkos.MockMount.xml
            ${CMAKE_CURRENT_SOURCE_DIR}/Messier-1-40-alt0.esl
            ${CMAKE_CURRENT_SOURCE_DIR}/Messier-1-40-alt30.esl
            ${CMAKE_CURRENT_SOURCE_DIR}/Messier-1-40.esq
            ${CMAKE_CURRENT_BINARY_DIR})

ADD_TEST(NAME TestEkosSchedulerOps COMMAND test_ekos_scheduler_ops)
# A full run takes about 210 s
SET_TESTS_PROPERTIES( TestEkosSchedulerOps PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# Weather tests with the INDI simulators. Each test function must run in a process of its own.
ADD_EXECUTABLE(test_ekos_scheduler_weather ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_scheduler_helper.cpp test_ekos_scheduler_weather.cpp)
TARGET_LINK_LIBRARIES(test_ekos_scheduler_weather ${KSTARS_UI_EKOS_LIBS})
SET(SCHEDULER_WEATHER_TESTS
    testWeatherSoftShutdownSimulator
    testWeatherHardShutdownSimulator
    testWeatherMonitoringModeSimulator
    testWeatherRecoveryAfterDawnRunsShutdown)
SET(SCHEDULER_WEATHER_TEST_NAMES)
FOREACH(weather_test ${SCHEDULER_WEATHER_TESTS})
    ADD_TEST(NAME TestEkosSchedulerWeather_${weather_test} COMMAND test_ekos_scheduler_weather ${weather_test})
    SET_TESTS_PROPERTIES( TestEkosSchedulerWeather_${weather_test} PROPERTIES LABELS "stable;ui" TIMEOUT 400 )
    LIST(APPEND SCHEDULER_WEATHER_TEST_NAMES TestEkosSchedulerWeather_${weather_test})
ENDFOREACH()

# Task queue dome tests with the INDI simulators. Each test function starts its own profile
# and must run in a process of its own.
ADD_EXECUTABLE(test_ekos_taskqueue_dome ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_taskqueue_dome.cpp)
TARGET_LINK_LIBRARIES(test_ekos_taskqueue_dome ${KSTARS_UI_EKOS_LIBS})
SET(TASKQUEUE_DOME_TESTS
    testDomeWithShutterSimulator
    testRollOffWithoutShutterSimulator)
SET(TASKQUEUE_DOME_TEST_NAMES)
FOREACH(dome_test ${TASKQUEUE_DOME_TESTS})
    ADD_TEST(NAME TestEkosTaskQueueDome_${dome_test} COMMAND test_ekos_taskqueue_dome ${dome_test})
    SET_TESTS_PROPERTIES( TestEkosTaskQueueDome_${dome_test} PROPERTIES LABELS "stable;ui" TIMEOUT 400 )
    LIST(APPEND TASKQUEUE_DOME_TEST_NAMES TestEkosTaskQueueDome_${dome_test})
ENDFOREACH()

# Observatory module with the INDI dome and weather simulators. Each test function starts its own
# profile and must run in a process of its own.
ADD_EXECUTABLE(test_ekos_observatory ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_observatory.cpp)
TARGET_LINK_LIBRARIES(test_ekos_observatory ${KSTARS_UI_EKOS_LIBS})
SET(OBSERVATORY_TESTS
    testWeatherAlertSimulator
    testReconnectSimulator
    testRelativeMoveSimulator)
SET(OBSERVATORY_TEST_NAMES)
FOREACH(observatory_test ${OBSERVATORY_TESTS})
    ADD_TEST(NAME TestEkosObservatory_${observatory_test} COMMAND test_ekos_observatory ${observatory_test})
    SET_TESTS_PROPERTIES( TestEkosObservatory_${observatory_test} PROPERTIES LABELS "stable;ui" TIMEOUT 400 )
    LIST(APPEND OBSERVATORY_TEST_NAMES TestEkosObservatory_${observatory_test})
ENDFOREACH()

ADD_EXECUTABLE(test_artificial_horizon ${KSTARS_UI_EKOS_SRC} test_artificial_horizon.cpp)
TARGET_LINK_LIBRARIES(test_artificial_horizon ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestArtificialHorizon COMMAND test_artificial_horizon)
SET_TESTS_PROPERTIES( TestArtificialHorizon PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# FITS Viewer UI (file dialogs, side panels, blinking a directory); no INDI devices
ADD_EXECUTABLE(test_fitsviewer ${KSTARS_UI_EKOS_SRC} test_fitsviewer.cpp)
TARGET_LINK_LIBRARIES(test_fitsviewer ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestFITSViewer COMMAND test_fitsviewer)
SET_TESTS_PROPERTIES( TestFITSViewer PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# JM 2021-10.16 PHD2 test often fails in CI so it is excluded now until it is fixed.
#ADD_EXECUTABLE(test_ekos_guide ${KSTARS_UI_EKOS_SRC} test_ekos_guide.cpp)
#TARGET_LINK_LIBRARIES(test_ekos_guide ${KSTARS_UI_EKOS_LIBS})
#ADD_CUSTOM_COMMAND( TARGET test_ekos_guide POST_BUILD
    #COMMAND ${CMAKE_COMMAND} -E copy
            #${CMAKE_CURRENT_SOURCE_DIR}/phd2_Simulators.PHDGuidingV2
            #${CMAKE_CURRENT_BINARY_DIR}/.PHDGuidingV2)
#ADD_TEST(NAME TestEkosGuide COMMAND test_ekos_guide)
#SET_TESTS_PROPERTIES( TestEkosGuide PROPERTIES LABELS "unstable;ui" TIMEOUT 600 )

# Telescope, CCD and Guide Simulators, internal guider; no index files needed
ADD_EXECUTABLE(test_ekos_guide_diagnosis ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_guide_diagnosis.cpp)
TARGET_LINK_LIBRARIES(test_ekos_guide_diagnosis ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosGuideDiagnosis COMMAND test_ekos_guide_diagnosis)
SET_TESTS_PROPERTIES( TestEkosGuideDiagnosis PROPERTIES LABELS "ui" TIMEOUT 900 RESOURCE_LOCK "kstars-ui" )

# Telescope, CCD and Guide Simulators, internal guider, real scheduler; no index files needed
ADD_EXECUTABLE(test_ekos_scheduler_guide_recovery ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_capture_helper.cpp
               test_ekos_scheduler_guide_recovery.cpp)
TARGET_LINK_LIBRARIES(test_ekos_scheduler_guide_recovery ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosSchedulerGuideRecovery COMMAND test_ekos_scheduler_guide_recovery)
SET_TESTS_PROPERTIES( TestEkosSchedulerGuideRecovery PROPERTIES LABELS "ui" TIMEOUT 900 RESOURCE_LOCK "kstars-ui" )

ADD_EXECUTABLE(test_ekos_guide_gpgperiod ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_guide_gpgperiod.cpp)
TARGET_LINK_LIBRARIES(test_ekos_guide_gpgperiod ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosGuideGPGPeriod COMMAND test_ekos_guide_gpgperiod)
SET_TESTS_PROPERTIES( TestEkosGuideGPGPeriod PROPERTIES LABELS "ui" TIMEOUT 600 )

# Manual dither with and without a guide camera, internal guider
ADD_EXECUTABLE(test_ekos_guide_manual_dither ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_guide_manual_dither.cpp)
TARGET_LINK_LIBRARIES(test_ekos_guide_manual_dither ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosGuideManualDither COMMAND test_ekos_guide_manual_dither)
SET_TESTS_PROPERTIES( TestEkosGuideManualDither PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# Guide Simulator resolution switch (CCD_RESOLUTION), internal guider; no index files needed
ADD_EXECUTABLE(test_ekos_guide_resolution ${KSTARS_UI_EKOS_SRC} test_ekos_helper.cpp test_ekos_guide_resolution.cpp)
TARGET_LINK_LIBRARIES(test_ekos_guide_resolution ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosGuideResolution COMMAND test_ekos_guide_resolution)
SET_TESTS_PROPERTIES( TestEkosGuideResolution PROPERTIES LABELS "ui" TIMEOUT 900 RESOURCE_LOCK "kstars-ui" )

ADD_EXECUTABLE(test_ekos_mount ${KSTARS_UI_EKOS_SRC} test_ekos_mount.cpp)
TARGET_LINK_LIBRARIES(test_ekos_mount ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosMount COMMAND test_ekos_mount)
SET_TESTS_PROPERTIES( TestEkosMount PROPERTIES LABELS "no-xvfb;ui" TIMEOUT 600 )

ADD_EXECUTABLE(test_catalog_download ${KSTARS_UI_EKOS_SRC} test_catalog_download.cpp)
TARGET_LINK_LIBRARIES(test_catalog_download ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestCatalogDownload COMMAND test_catalog_download)
SET_TESTS_PROPERTIES( TestCatalogDownload PROPERTIES
    LABELS "stable;ui"
    TIMEOUT 600
    ENVIRONMENT "QTEST_FUNCTION_TIMEOUT=600000"
)

# Creates its own KStars instance and closes it while it loads, so it does not use the startup wizards
ADD_EXECUTABLE(test_kstars_close_while_loading ${KSTARS_UI_TESTS_SRC} test_kstars_close_while_loading.cpp)
TARGET_LINK_LIBRARIES(test_kstars_close_while_loading ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestKStarsCloseWhileLoading COMMAND test_kstars_close_while_loading)
SET_TESTS_PROPERTIES( TestKStarsCloseWhileLoading PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# Creates its own KStars instance and closes it while the Imaging Planner loads its catalog
ADD_EXECUTABLE(test_imagingplanner_close_while_loading ${KSTARS_UI_TESTS_SRC} test_imagingplanner_close_while_loading.cpp)
TARGET_LINK_LIBRARIES(test_imagingplanner_close_while_loading ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestImagingPlannerCloseWhileLoading COMMAND test_imagingplanner_close_while_loading)
SET_TESTS_PROPERTIES( TestImagingPlannerCloseWhileLoading PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The gain and offset of the frames when Capture loads its settings before it knows the camera's ranges.
# Creates its own KStars instance and uses a camera that no INDI server sends.
ADD_EXECUTABLE(test_ekos_capture_settings ${KSTARS_UI_TESTS_SRC} test_ekos_capture_settings.cpp)
TARGET_LINK_LIBRARIES(test_ekos_capture_settings ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosCaptureSettings COMMAND test_ekos_capture_settings)
SET_TESTS_PROPERTIES( TestEkosCaptureSettings PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The Align module's delayed steps (polar alignment settling, rotator check) after Ekos stops.
# Creates its own KStars instance; no INDI server is used.
ADD_EXECUTABLE(test_ekos_align_timers ${KSTARS_UI_TESTS_SRC} test_ekos_align_timers.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align_timers ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosAlignTimers COMMAND test_ekos_align_timers)
SET_TESTS_PROPERTIES( TestEkosAlignTimers PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The options sent to the INDI Astrometry driver, and failed solves with it.
# Creates its own KStars instance; no INDI server is used.
ADD_EXECUTABLE(test_ekos_align_remote ${KSTARS_UI_TESTS_SRC} test_ekos_align_remote.cpp)
TARGET_LINK_LIBRARIES(test_ekos_align_remote ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosAlignRemote COMMAND test_ekos_align_remote)
SET_TESTS_PROPERTIES( TestEkosAlignRemote PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The gain and temperatures the Dark Library takes its frames with, after Capture has checked the camera again.
# Creates its own KStars instance and uses a camera that no INDI server sends.
ADD_EXECUTABLE(test_ekos_darklibrary_settings ${KSTARS_UI_TESTS_SRC} test_ekos_darklibrary_settings.cpp)
TARGET_LINK_LIBRARIES(test_ekos_darklibrary_settings ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosDarkLibrarySettings COMMAND test_ekos_darklibrary_settings)
SET_TESTS_PROPERTIES( TestEkosDarkLibrarySettings PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The combo box settings of the Ekos modules, as EkosLive clients set them, in a translated KStars.
# Creates its own KStars instance; no INDI server is used.
ADD_EXECUTABLE(test_ekos_combo_settings ${KSTARS_UI_TESTS_SRC} test_ekos_combo_settings.cpp)
TARGET_LINK_LIBRARIES(test_ekos_combo_settings ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestEkosComboSettings COMMAND test_ekos_combo_settings)
SET_TESTS_PROPERTIES( TestEkosComboSettings PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# The sky objects the FITS Viewer finds in mono and color plate-solved images
ADD_EXECUTABLE(test_fits_sky_objects ${KSTARS_UI_EKOS_SRC} test_fits_sky_objects.cpp)
TARGET_LINK_LIBRARIES(test_fits_sky_objects ${KSTARS_UI_EKOS_LIBS})
ADD_TEST(NAME TestFITSSkyObjects COMMAND test_fits_sky_objects)
SET_TESTS_PROPERTIES( TestFITSSkyObjects PROPERTIES LABELS "stable;ui" TIMEOUT 600 )

# These UI tests share global resources (KStars instance, INDI simulators, DBus services) and are not safe to run in parallel.
set_tests_properties(
    TestEkosSimulator
    TestEkosFocus
    TestEkosCapture
    TestEkosFilterWheel
    TestEkosBuildFilterOffsets
    TestEkosMeridianFlipState
    TestEkosScheduler
    TestEkosSchedulerOps
    ${SCHEDULER_WEATHER_TEST_NAMES}
    ${TASKQUEUE_DOME_TEST_NAMES}
    ${OBSERVATORY_TEST_NAMES}
    TestArtificialHorizon
    TestFITSViewer
    TestEkosMount
    TestCatalogDownload
    TestKStarsCloseWhileLoading
    TestImagingPlannerCloseWhileLoading
    TestEkosCaptureSettings
    TestEkosAlignTimers
    TestEkosDarkLibrarySettings
    TestFITSSkyObjects
    TestEkosGuideManualDither
    PROPERTIES RESOURCE_LOCK kstars-ui
)

ELSE ()

# JM 2010-10-15: Disable this test due to issues in CI
#ADD_EXECUTABLE(test_kstars_ui ${KSTARS_UI_TESTS_SRC})
#TARGET_LINK_LIBRARIES(test_kstars_ui ${TEST_LIBRARIES})
#ADD_TEST(NAME TestKstarsUI COMMAND test_kstars_ui)

ENDIF ()
