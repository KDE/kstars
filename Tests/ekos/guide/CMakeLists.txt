SET( StarCorrespondenceTests_SRCS teststarcorrespondence.cpp  )

IF (INDI_FOUND)
  INCLUDE_DIRECTORIES(${INDI_INCLUDE_DIR})
  ADD_EXECUTABLE( testguidestars testguidestars.cpp )
  TARGET_LINK_LIBRARIES( testguidestars ${TEST_LIBRARIES})
  ADD_TEST( NAME GuideStarsTest COMMAND testguidestars )
  SET_TESTS_PROPERTIES( GuideStarsTest PROPERTIES LABELS "stable")
ENDIF ()

ADD_EXECUTABLE( teststarcorrespondence teststarcorrespondence.cpp )
TARGET_LINK_LIBRARIES( teststarcorrespondence ${TEST_LIBRARIES})
ADD_TEST( NAME StarCorrespondenceTest COMMAND teststarcorrespondence )
SET_TESTS_PROPERTIES( StarCorrespondenceTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testcalibrationprocess testcalibrationprocess.cpp )
TARGET_LINK_LIBRARIES( testcalibrationprocess ${TEST_LIBRARIES})
ADD_TEST( NAME CalibrationProcessTest COMMAND testcalibrationprocess )
SET_TESTS_PROPERTIES( CalibrationProcessTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testinternalguider testinternalguider.cpp )
TARGET_LINK_LIBRARIES( testinternalguider ${TEST_LIBRARIES})
ADD_TEST( NAME InternalGuiderTest COMMAND testinternalguider )
SET_TESTS_PROPERTIES( InternalGuiderTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testaiblend testaiblend.cpp )
TARGET_LINK_LIBRARIES( testaiblend ${TEST_LIBRARIES})
ADD_TEST( NAME AIBlendTest COMMAND testaiblend )
SET_TESTS_PROPERTIES( AIBlendTest PROPERTIES LABELS "stable")


ADD_EXECUTABLE( testguidediagnosis testguidediagnosis.cpp )
TARGET_LINK_LIBRARIES( testguidediagnosis ${TEST_LIBRARIES})
ADD_TEST( NAME GuideDiagnosisTest COMMAND testguidediagnosis )
SET_TESTS_PROPERTIES( GuideDiagnosisTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testphd2 testphd2.cpp )
TARGET_LINK_LIBRARIES( testphd2 ${TEST_LIBRARIES})
ADD_TEST( NAME PHD2Test COMMAND testphd2 )
SET_TESTS_PROPERTIES( PHD2Test PROPERTIES LABELS "stable")
