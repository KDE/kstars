IF (INDI_FOUND)
INCLUDE_DIRECTORIES(${INDI_INCLUDE_DIR})

ADD_EXECUTABLE( test_ekos_rotatorutils testrotatorutils.cpp )
TARGET_LINK_LIBRARIES( test_ekos_rotatorutils ${TEST_LIBRARIES})
ADD_TEST( NAME RotatorUtilsTest COMMAND test_ekos_rotatorutils )
SET_TESTS_PROPERTIES( RotatorUtilsTest PROPERTIES LABELS "stable")
ENDIF ()
