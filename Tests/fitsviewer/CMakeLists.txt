if (StellarSolver_FOUND)
ADD_EXECUTABLE( testfitsdata testfitsdata.cpp )
TARGET_LINK_LIBRARIES( testfitsdata ${TEST_LIBRARIES})
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/m47_sim_stars.fits
            ${CMAKE_CURRENT_BINARY_DIR}/m47_sim_stars.fits)
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/ngc4535-autofocus1.fits
            ${CMAKE_CURRENT_BINARY_DIR}/ngc4535-autofocus1.fits)
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/ngc4535-autofocus2.fits
            ${CMAKE_CURRENT_BINARY_DIR}/ngc4535-autofocus2.fits)
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/ngc4535-autofocus3.fits
            ${CMAKE_CURRENT_BINARY_DIR}/ngc4535-autofocus3.fits)
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/bahtinov-focus.fits
            ${CMAKE_CURRENT_BINARY_DIR}/bahtinov-focus.fits)
ADD_CUSTOM_COMMAND( TARGET testfitsdata POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/header_with_slashes.fits
            ${CMAKE_CURRENT_BINARY_DIR}/header_with_slashes.fits)
ADD_TEST( NAME FitsDataTest COMMAND testfitsdata )
SET_TESTS_PROPERTIES( FitsDataTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testfitshistogram testfitshistogram.cpp )
TARGET_LINK_LIBRARIES( testfitshistogram ${TEST_LIBRARIES})
ADD_TEST( NAME FitsHistogramTest COMMAND testfitshistogram )
SET_TESTS_PROPERTIES( FitsHistogramTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( teststackmemoryestimator teststackmemoryestimator.cpp )
TARGET_LINK_LIBRARIES( teststackmemoryestimator ${TEST_LIBRARIES})
ADD_TEST( NAME StackMemoryEstimatorTest COMMAND teststackmemoryestimator )
SET_TESTS_PROPERTIES( StackMemoryEstimatorTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testfitsstack testfitsstack.cpp )
TARGET_LINK_LIBRARIES( testfitsstack ${TEST_LIBRARIES})
ADD_TEST( NAME FitsStackTest COMMAND testfitsstack )
SET_TESTS_PROPERTIES( FitsStackTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testfitsdirwatcher testfitsdirwatcher.cpp )
TARGET_LINK_LIBRARIES( testfitsdirwatcher ${TEST_LIBRARIES})
ADD_TEST( NAME FitsDirWatcherTest COMMAND testfitsdirwatcher )
SET_TESTS_PROPERTIES( FitsDirWatcherTest PROPERTIES LABELS "stable")

ADD_EXECUTABLE( testsolverbenchmark testsolverbenchmark.cpp )
TARGET_LINK_LIBRARIES( testsolverbenchmark ${TEST_LIBRARIES})
ADD_TEST( NAME SolverBenchmarkTest COMMAND testsolverbenchmark )
SET_TESTS_PROPERTIES( SolverBenchmarkTest PROPERTIES LABELS "benchmark")
endif()

ADD_EXECUTABLE( testblinklist testblinklist.cpp )
TARGET_LINK_LIBRARIES( testblinklist ${TEST_LIBRARIES})
ADD_TEST( NAME BlinkListTest COMMAND testblinklist )
SET_TESTS_PROPERTIES( BlinkListTest PROPERTIES LABELS "stable")
