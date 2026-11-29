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
set(VITA_VERSION "01.01")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -Wextra -std=gnu11")

add_executable(fluxvita
  src/main.c
  src/net.c
  src/model.c
  third_party/cJSON/cJSON.c
)
target_include_directories(fluxvita PRIVATE src third_party/cJSON)
target_compile_definitions(fluxvita PRIVATE CURL_STATICLIB)

# Order matters for static libraries: users come before what they use.
target_link_libraries(fluxvita
  vita2d freetype png jpeg
  curl ssl crypto zstd z
  pthread m
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceAppUtil_stub SceAppMgr_stub
  SceCommonDialog_stub SceSysmodule_stub ScePgf_stub ScePvf_stub
  SceNet_stub SceNetCtl_stub SceRtc_stub SceSysmem_stub SceKernelThreadMgr_stub
  SceKernelModulemgr_stub SceIofilemgr_stub SceProcessmgr_stub
)

vita_create_self(eboot.bin fluxvita)
vita_create_vpk(fluxvita.vpk ${VITA_TITLEID} eboot.bin
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE assets/cacert.pem assets/cacert.pem
)
