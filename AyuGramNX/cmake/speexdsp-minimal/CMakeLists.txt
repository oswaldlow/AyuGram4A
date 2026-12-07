cmake_minimum_required(VERSION 3.16)
project(tg3ds_speex_echo LANGUAGES C)
get_filename_component(SPEEX_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../vendor/speexdsp" ABSOLUTE)
add_library(speex-echo STATIC
    ${SPEEX_ROOT}/libspeexdsp/mdf.c
    ${SPEEX_ROOT}/libspeexdsp/fftwrap.c
    ${SPEEX_ROOT}/libspeexdsp/kiss_fft.c
    ${SPEEX_ROOT}/libspeexdsp/kiss_fftr.c)
target_include_directories(speex-echo PUBLIC ${SPEEX_ROOT}/include ${CMAKE_CURRENT_LIST_DIR})
target_compile_definitions(speex-echo PRIVATE FIXED_POINT USE_KISS_FFT "EXPORT=")
# The fixed-point upstream implementation intentionally uses wrapping integer
# arithmetic. The host uses the portable arithmetic; ARM11 can use upstream
# ARMv5E DSP instructions without shortening the filter or disabling AEC.
target_compile_options(speex-echo PRIVATE -fwrapv -fno-strict-aliasing)
include(CheckCSourceCompiles)
check_c_source_compiles("
#ifndef __arm__
#error ARM instruction set required
#endif
int main(void) {
    int result, a = 1, b = 2;
    __asm__(\"smulwb %0, %1, %2\" : \"=r\"(result) : \"r\"(a), \"r\"(b));
    return result;
}" TG3DS_SPEEX_ARM5E)
if(TG3DS_SPEEX_ARM5E)
    target_compile_definitions(speex-echo PRIVATE ARM5E_ASM)
endif()
set_target_properties(speex-echo PROPERTIES C_STANDARD 99)
