# Tests for kstars/ekos/observatory/

IF (INDI_FOUND)
INCLUDE_DIRECTORIES(${INDI_INCLUDE_DIR})

ADD_EXECUTABLE( test_observatory test_observatory.cpp )
TARGET_LINK_LIBRARIES( test_observatory ${TEST_LIBRARIES} )
ADD_TEST( NAME TestObservatory COMMAND test_observatory )
SET_TESTS_PROPERTIES( TestObservatory PROPERTIES LABELS "stable" )
ENDIF()
