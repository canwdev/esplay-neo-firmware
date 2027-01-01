cmake_minimum_required(VERSION 3.20)
project(preview_audio_lyrics_test C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

enable_testing()

add_executable(preview_audio_lyrics_test
  preview_audio_lyrics_test.c
  ../main/preview/preview_audio/preview_audio_lrc.c
  ../main/text/text_encoding.c
  ../main/natural_sort.c
  ../../esplay-sdk/hal-drivers/id3.c
)
target_include_directories(preview_audio_lyrics_test PRIVATE
  ../main/preview/preview_audio
  ../main
  ../main/text
  ../hal
  ../../esplay-sdk/hal-drivers/include
)
if(MSVC)
  target_compile_options(preview_audio_lyrics_test PRIVATE /utf-8)
endif()
add_test(NAME preview_audio_lyrics_test COMMAND preview_audio_lyrics_test)
