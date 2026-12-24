# Tests for kstars/ekos/observatory/

IF (INDI_FOUND)
INCLUDE_DIRECTORIES(${INDI_INCLUDE_DIR})

ADD_EXECUTABLE( test_observatory test_observatory.cpp )
TARGET_LINK_LIBRARIES( test_observatory ${TEST_LIBRARIES} )
ADD_TEST( NAME TestObservatory COMMAND test_observatory )
SET_TESTS_PROPERTIES( TestObservatory PROPERTIES LABELS "stable" )

ADD_EXECUTABLE( test_observatoryprocess test_observatoryprocess.cpp )
TARGET_LINK_LIBRARIES( test_observatoryprocess ${TEST_LIBRARIES} )
ADD_TEST( NAME TestObservatoryProcess COMMAND test_observatoryprocess )
SET_TESTS_PROPERTIES( TestObservatoryProcess PROPERTIES LABELS "stable" )
ENDIF()

# The observatory logic holds no widgets, so that it can be used and tested without the panel
SET( OBSERVATORY_LOGIC_FILES
    ${CMAKE_SOURCE_DIR}/kstars/ekos/observatory/observatoryprocess.h
    ${CMAKE_SOURCE_DIR}/kstars/ekos/observatory/observatoryprocess.cpp )
SET( WIDGET_INCLUDE_DIRS "" )
FOREACH( widget_target Qt${QT_MAJOR_VERSION}::Widgets KF${QT_MAJOR_VERSION}::WidgetsAddons )
    GET_TARGET_PROPERTY( dirs ${widget_target} INTERFACE_INCLUDE_DIRECTORIES )
    FOREACH( dir IN LISTS dirs )
        IF( dir MATCHES "/(QtWidgets|KWidgetsAddons)$" )
            LIST( APPEND WIDGET_INCLUDE_DIRS ${dir} )
        ENDIF()
    ENDFOREACH()
ENDFOREACH()
ADD_TEST( NAME TestObservatoryLogicNoWidgets
    COMMAND ${CMAKE_COMMAND} "-DFILES=${OBSERVATORY_LOGIC_FILES}" "-DWIDGET_INCLUDE_DIRS=${WIDGET_INCLUDE_DIRS}"
            -P ${CMAKE_CURRENT_SOURCE_DIR}/check_no_widgets.cmake )
SET_TESTS_PROPERTIES( TestObservatoryLogicNoWidgets PROPERTIES LABELS "stable" )
