ADD_EXECUTABLE( testopticaltrainsettings testopticaltrainsettings.cpp )
TARGET_LINK_LIBRARIES( testopticaltrainsettings ${TEST_LIBRARIES})
ADD_TEST( NAME OpticalTrainSettingsTest COMMAND testopticaltrainsettings )
SET_TESTS_PROPERTIES( OpticalTrainSettingsTest PROPERTIES LABELS "stable")

# The optical train manager itself
IF (INDI_FOUND)
    ADD_EXECUTABLE( testopticaltrainmanager testopticaltrainmanager.cpp )
    TARGET_LINK_LIBRARIES( testopticaltrainmanager ${TEST_LIBRARIES})
    ADD_TEST( NAME OpticalTrainManagerTest COMMAND testopticaltrainmanager )
    SET_TESTS_PROPERTIES( OpticalTrainManagerTest PROPERTIES LABELS "stable")
ENDIF ()
