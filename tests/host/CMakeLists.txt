cmake_minimum_required(VERSION 3.16)

project(battlestation_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

add_compile_options(-Wall -Wextra -Werror)

set(ENGINE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/engine")
set(SERVICES_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../main/services")

add_executable(test_fft
    test_fft.c
    "${ENGINE_DIR}/audio_fft.c"
    "${ENGINE_DIR}/audio_features.c"
)
target_include_directories(test_fft PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_fft PRIVATE m)

add_executable(test_features
    test_features.c
    "${ENGINE_DIR}/audio_fft.c"
    "${ENGINE_DIR}/audio_features.c"
)
target_include_directories(test_features PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_features PRIVATE m)

add_executable(test_mixer
    test_mixer.c
    "${ENGINE_DIR}/audio_mixer.c"
)
target_include_directories(test_mixer PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_mixer PRIVATE m)

add_executable(test_organism
    test_organism.c
    "${ENGINE_DIR}/organism_engine.c"
    "${ENGINE_DIR}/organism_fx.c"
    "${ENGINE_DIR}/organism_audio_fx.c"
    "${ENGINE_DIR}/organism_raster.c"
)
target_include_directories(test_organism PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_organism PRIVATE m)

# Golden frames: optimised (-O2, the frames are full panel size) with float
# contraction off so the optimisation level cannot change float results.
add_executable(test_organism_golden
    test_organism_golden.c
    "${ENGINE_DIR}/organism_engine.c"
    "${ENGINE_DIR}/organism_fx.c"
    "${ENGINE_DIR}/organism_audio_fx.c"
    "${ENGINE_DIR}/organism_raster.c"
)
target_include_directories(test_organism_golden PRIVATE "${ENGINE_DIR}")
target_compile_options(test_organism_golden PRIVATE -O2 -ffp-contract=off)
find_package(Threads REQUIRED)
target_link_libraries(test_organism_golden PRIVATE m Threads::Threads)

add_executable(test_organism_raster
    test_organism_raster.c
    "${ENGINE_DIR}/organism_raster.c"
)
target_include_directories(test_organism_raster PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_organism_raster PRIVATE m)

add_executable(test_tuner
    test_tuner.c
    "${ENGINE_DIR}/tuner_engine.c"
)
target_include_directories(test_tuner PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_tuner PRIVATE m)

add_executable(test_tone
    test_tone.c
    "${ENGINE_DIR}/tone_engine.c"
)
target_include_directories(test_tone PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_tone PRIVATE m)

add_executable(test_metronome
    test_metronome.c
    "${ENGINE_DIR}/metronome.c"
)
target_include_directories(test_metronome PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_metronome PRIVATE m)

add_executable(test_settings
    test_settings.c
    "${ENGINE_DIR}/settings_codec.c"
)
target_include_directories(test_settings PRIVATE "${ENGINE_DIR}")
target_link_libraries(test_settings PRIVATE m)

add_executable(test_ws_reasm
    test_ws_reasm.c
    "${SERVICES_DIR}/ha_ws_reasm.c"
)
target_include_directories(test_ws_reasm PRIVATE "${SERVICES_DIR}")

enable_testing()

add_test(NAME fft_spectrum COMMAND test_fft)
add_test(NAME features_levels COMMAND test_features)
add_test(NAME mixer COMMAND test_mixer)
add_test(NAME organism COMMAND test_organism)
add_test(NAME organism_golden COMMAND test_organism_golden)
add_test(NAME organism_raster COMMAND test_organism_raster)
add_test(NAME tuner COMMAND test_tuner)
add_test(NAME tone COMMAND test_tone)
add_test(NAME metronome COMMAND test_metronome)
add_test(NAME settings COMMAND test_settings)
add_test(NAME ws_reasm COMMAND test_ws_reasm)
