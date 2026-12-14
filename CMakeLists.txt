cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Set the VITASDK environment variable first (see README.md)")
  endif()
endif()

project(fluxvita C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "FluxVita")
set(VITA_TITLEID "FLUX00001")
set(VITA_VERSION "02.40")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra -std=gnu11")

# libpng is built here rather than taken from the SDK. The SDK's libpng.a was
# compiled with a smaller jmp_buf than the current setjmp() writes, so the first
# PNG decoded overwrote a return address and crashed the app. Do not link "png".
set(PNG_NAMES png pngerror pngget pngmem pngpread pngread pngrio pngrtran
  pngrutil pngset pngtrans pngwio pngwrite pngwtran pngwutil)
set(PNG_SOURCES "")
foreach(name ${PNG_NAMES})
  list(APPEND PNG_SOURCES third_party/libpng/${name}.c)
endforeach()
add_library(fvpng STATIC ${PNG_SOURCES})
target_include_directories(fvpng PUBLIC third_party/libpng)
target_compile_definitions(fvpng PRIVATE PNG_ARM_NEON_OPT=0)
target_compile_options(fvpng PRIVATE -O2 -w)

add_executable(fluxvita
  src/main.c
  src/net.c
  src/model.c
  src/images.c
  src/photo.c
  src/save.c
  src/attach.c
  src/camera.c
  src/when.c
  src/gesture.c
  third_party/cJSON/cJSON.c
)
target_include_directories(fluxvita PRIVATE src third_party/cJSON)
target_compile_definitions(fluxvita PRIVATE CURL_STATICLIB)

# Order matters for static libraries: users come before what they use.
target_link_libraries(fluxvita
  vita2d freetype fvpng jpeg
  curl ssl crypto zstd z
  pthread m
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceAppUtil_stub SceAppMgr_stub
  SceCommonDialog_stub SceSysmodule_stub ScePgf_stub ScePvf_stub
  SceNet_stub SceNetCtl_stub SceRtc_stub SceSysmem_stub SceKernelThreadMgr_stub
  SceKernelModulemgr_stub SceIofilemgr_stub SceProcessmgr_stub SceCamera_stub SceTouch_stub
)

# UNSAFE gives access to the whole memory card, which is needed to read
# ux0:picture and ux0:video when choosing a file to send.
vita_create_self(eboot.bin fluxvita UNSAFE)
vita_create_vpk(fluxvita.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE assets/cacert.pem assets/cacert.pem
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/pic0.png sce_sys/pic0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
)
