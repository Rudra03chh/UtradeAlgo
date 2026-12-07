add_library(  SampleClearingAlgo MODULE       
       externalInterface.cpp
       ../common/common.cpp
       sampleClearingAlgo.cpp
)
include_directories(../common)

target_include_directories(SampleClearingAlgo PRIVATE
    ${CMAKE_SOURCE_DIR}/FileHandle
    ${CMAKE_SOURCE_DIR}/Greeks
)
