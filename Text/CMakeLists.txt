add_library(TextCore STATIC Core/TextLayout.cpp)
target_compile_features(TextCore PUBLIC cxx_std_20)
target_include_directories(TextCore PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/Core>)
add_library(CGLib::Text ALIAS TextCore)
