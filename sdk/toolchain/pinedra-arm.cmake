# CMake toolchain file for the MiSTer's ARM with the Pinedra SDK, inside the SDK's build container:
#     cmake -DCMAKE_TOOLCHAIN_FILE=$SDK/toolchain/pinedra-arm.cmake -S . -B build
# Pinedra's libraries (lib/) and headers (include/) come first; the container's armhf libraries
# (/usr/lib/arm-linux-gnueabihf) after them, for what Pinedra does not bring (libpng, zlib, ...).
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)
set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabihf-g++)
get_filename_component(PINEDRA_SDK "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(CMAKE_C_FLAGS_INIT "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -I${PINEDRA_SDK}/include")
set(CMAKE_CXX_FLAGS_INIT "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -I${PINEDRA_SDK}/include")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-L${PINEDRA_SDK}/lib")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-L${PINEDRA_SDK}/lib")
set(CMAKE_FIND_ROOT_PATH "${PINEDRA_SDK}" /usr/arm-linux-gnueabihf /usr/lib/arm-linux-gnueabihf)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY BOTH)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE BOTH)
set(CMAKE_LIBRARY_ARCHITECTURE arm-linux-gnueabihf)
# find_package(SDL2) and pkg-config find Pinedra's SDL2 2.30.9 (lib/pkgconfig)
set(ENV{PKG_CONFIG_LIBDIR} "${PINEDRA_SDK}/lib/pkgconfig:/usr/lib/arm-linux-gnueabihf/pkgconfig")
set(OPENGL_gl_LIBRARY "${PINEDRA_SDK}/lib/libGL.so")
set(OPENGL_glu_LIBRARY "${PINEDRA_SDK}/lib/libGLU.so")
