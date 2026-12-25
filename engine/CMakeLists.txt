add_library(moder_engine STATIC
    src/Fft.cpp
    src/Wavetable.cpp
    src/WavFile.cpp
    src/Multisample.cpp
    src/Synth.cpp
    src/Warp.cpp
    src/Sculpt.cpp
    src/AnalogModels.cpp
    src/Filter.cpp
    src/Spectral.cpp
    src/WaveChain.cpp
    src/Granular.cpp)

target_include_directories(moder_engine PUBLIC include)
target_compile_features(moder_engine PUBLIC cxx_std_20)
set_target_properties(moder_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(moder_engine PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
endif()

find_package(Threads REQUIRED)
target_link_libraries(moder_engine PUBLIC Threads::Threads) # analog tables build on worker threads
