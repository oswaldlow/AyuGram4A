cmake_minimum_required(VERSION 3.16)
project(tg3ds_thorvg_minimal LANGUAGES CXX)

if(NOT DEFINED THORVG_ROOT)
  get_filename_component(THORVG_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../vendor/thorvg" ABSOLUTE)
endif()

set(THORVG_SOURCES
  src/common/tvgCompressor.cpp
  src/common/tvgMath.cpp
  src/common/tvgStr.cpp
  src/renderer/tvgAccessor.cpp
  src/renderer/tvgAnimation.cpp
  src/renderer/tvgCanvas.cpp
  src/renderer/tvgFill.cpp
  src/renderer/tvgInitializer.cpp
  src/renderer/tvgLoaderMgr.cpp
  src/renderer/tvgPaint.cpp
  src/renderer/tvgPicture.cpp
  src/renderer/tvgRender.cpp
  src/renderer/tvgSaver.cpp
  src/renderer/tvgScene.cpp
  src/renderer/tvgShape.cpp
  src/renderer/tvgTaskScheduler.cpp
  src/renderer/tvgText.cpp
  src/renderer/cpu_engine/tvgSwBlendOp.cpp
  src/renderer/cpu_engine/tvgSwFill.cpp
  src/renderer/cpu_engine/tvgSwImage.cpp
  src/renderer/cpu_engine/tvgSwMemPool.cpp
  src/renderer/cpu_engine/tvgSwPostEffect.cpp
  src/renderer/cpu_engine/tvgSwRaster.cpp
  src/renderer/cpu_engine/tvgSwRenderer.cpp
  src/renderer/cpu_engine/tvgSwRle.cpp
  src/renderer/cpu_engine/tvgSwShape.cpp
  src/renderer/cpu_engine/tvgSwStroke.cpp
  src/renderer/cpu_engine/tvgSwUtil.cpp
  src/loaders/raw/tvgRawLoader.cpp
  src/loaders/lottie/tvgLottieAnimation.cpp
  src/loaders/lottie/tvgLottieBuilder.cpp
  src/loaders/lottie/tvgLottieExpressions.cpp
  src/loaders/lottie/tvgLottieInterpolator.cpp
  src/loaders/lottie/tvgLottieLoader.cpp
  src/loaders/lottie/tvgLottieModel.cpp
  src/loaders/lottie/tvgLottieModifier.cpp
  src/loaders/lottie/tvgLottieParser.cpp
  src/loaders/lottie/tvgLottieParserHandler.cpp
  src/loaders/lottie/tvgLottieProperty.cpp)

list(TRANSFORM THORVG_SOURCES PREPEND "${THORVG_ROOT}/")

add_library(thorvg-minimal STATIC ${THORVG_SOURCES})
target_compile_features(thorvg-minimal PUBLIC cxx_std_17)
target_compile_definitions(thorvg-minimal PUBLIC TVG_STATIC)
target_include_directories(thorvg-minimal
  PUBLIC "${THORVG_ROOT}/inc"
  PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${THORVG_ROOT}/src/common"
    "${THORVG_ROOT}/src/renderer"
    "${THORVG_ROOT}/src/renderer/cpu_engine"
    "${THORVG_ROOT}/src/loaders"
    "${THORVG_ROOT}/src/loaders/raw"
    "${THORVG_ROOT}/src/loaders/lottie")
set_target_properties(thorvg-minimal PROPERTIES
  POSITION_INDEPENDENT_CODE OFF
  CXX_EXTENSIONS ON)

