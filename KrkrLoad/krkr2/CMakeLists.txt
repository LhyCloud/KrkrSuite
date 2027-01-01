cmake_minimum_required(VERSION 3.15)
cmake_policy(SET CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(tvpwin32 CXX C)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 90)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /Oy-")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /Oy-")

get_filename_component(KRKRSUITE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(KRKRSUITE_SOURCE_ROOT "${KRKRSUITE_ROOT}/source")
set(TOOLS_ROOT "${KRKRSUITE_SOURCE_ROOT}/tools")
set(WX_ROOT "${TOOLS_ROOT}/krkr2-deps/wxWidgets-2.8.12")
set(BOOST_ROOT "${TOOLS_ROOT}/krkr2-deps/boost_1_83_0")
set(ONIG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/onig")

file(GLOB_RECURSE CORE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.c")
# GraphicsLoaderImpl.cpp is included by PluginImpl.cpp.
list(FILTER CORE_SOURCES EXCLUDE REGEX "/visual/win32/GraphicsLoaderImpl\\.cpp$")
list(APPEND CORE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tools/win32/krdevui/ConfMainFrameUnit.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tools/win32/krdevui/ConfSettingsUnit.cpp")

set(CORE "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
set(CR "${CORE}/environ/win32")

file(GLOB BOOST_REGEX_SOURCES "${BOOST_ROOT}/libs/regex/src/*.cpp")
set(ONIG_SOURCES
    "${ONIG_ROOT}/src/regerror.c"
    "${ONIG_ROOT}/src/regparse.c"
    "${ONIG_ROOT}/src/regext.c"
    "${ONIG_ROOT}/src/regcomp.c"
    "${ONIG_ROOT}/src/regexec.c"
    "${ONIG_ROOT}/src/reggnu.c"
    "${ONIG_ROOT}/src/regenc.c"
    "${ONIG_ROOT}/src/regsyntax.c"
    "${ONIG_ROOT}/src/regtrav.c"
    "${ONIG_ROOT}/src/regversion.c"
    "${ONIG_ROOT}/src/st.c"
    "${ONIG_ROOT}/src/regposix.c"
    "${ONIG_ROOT}/src/regposerr.c"
    "${ONIG_ROOT}/src/onig_init.c"
    "${ONIG_ROOT}/src/unicode.c"
    "${ONIG_ROOT}/src/ascii.c"
    "${ONIG_ROOT}/src/utf8.c"
    "${ONIG_ROOT}/src/utf16_be.c"
    "${ONIG_ROOT}/src/utf16_le.c"
    "${ONIG_ROOT}/src/utf32_be.c"
    "${ONIG_ROOT}/src/utf32_le.c"
    "${ONIG_ROOT}/src/euc_jp.c"
    "${ONIG_ROOT}/src/sjis.c"
    "${ONIG_ROOT}/src/iso8859_1.c"
    "${ONIG_ROOT}/src/iso8859_2.c"
    "${ONIG_ROOT}/src/iso8859_3.c"
    "${ONIG_ROOT}/src/iso8859_4.c"
    "${ONIG_ROOT}/src/iso8859_5.c"
    "${ONIG_ROOT}/src/iso8859_6.c"
    "${ONIG_ROOT}/src/iso8859_7.c"
    "${ONIG_ROOT}/src/iso8859_8.c"
    "${ONIG_ROOT}/src/iso8859_9.c"
    "${ONIG_ROOT}/src/iso8859_10.c"
    "${ONIG_ROOT}/src/iso8859_11.c"
    "${ONIG_ROOT}/src/iso8859_13.c"
    "${ONIG_ROOT}/src/iso8859_14.c"
    "${ONIG_ROOT}/src/iso8859_15.c"
    "${ONIG_ROOT}/src/iso8859_16.c"
    "${ONIG_ROOT}/src/euc_tw.c"
    "${ONIG_ROOT}/src/euc_kr.c"
    "${ONIG_ROOT}/src/big5.c"
    "${ONIG_ROOT}/src/gb18030.c"
    "${ONIG_ROOT}/src/koi8_r.c"
    "${ONIG_ROOT}/src/cp1251.c"
    "${ONIG_ROOT}/src/euc_jp_prop.c"
    "${ONIG_ROOT}/src/sjis_prop.c"
    "${ONIG_ROOT}/src/unicode_unfold_key.c"
    "${ONIG_ROOT}/src/unicode_fold1_key.c"
    "${ONIG_ROOT}/src/unicode_fold2_key.c"
    "${ONIG_ROOT}/src/unicode_fold3_key.c")
set(NASM "${TOOLS_ROOT}/nasm/nasm.exe")
set(LIBWEBP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../libwebp")
set(LIBWEBP_SOURCES
    "${LIBWEBP_ROOT}/src/dec/alpha_dec.c"
    "${LIBWEBP_ROOT}/src/dec/buffer_dec.c"
    "${LIBWEBP_ROOT}/src/dec/frame_dec.c"
    "${LIBWEBP_ROOT}/src/dec/idec_dec.c"
    "${LIBWEBP_ROOT}/src/dec/io_dec.c"
    "${LIBWEBP_ROOT}/src/dec/quant_dec.c"
    "${LIBWEBP_ROOT}/src/dec/tree_dec.c"
    "${LIBWEBP_ROOT}/src/dec/vp8_dec.c"
    "${LIBWEBP_ROOT}/src/dec/vp8l_dec.c"
    "${LIBWEBP_ROOT}/src/dec/webp_dec.c"
    "${LIBWEBP_ROOT}/src/dsp/alpha_processing.c"
    "${LIBWEBP_ROOT}/src/dsp/alpha_processing_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/alpha_processing_sse41.c"
    "${LIBWEBP_ROOT}/src/dsp/cpu.c"
    "${LIBWEBP_ROOT}/src/dsp/dec.c"
    "${LIBWEBP_ROOT}/src/dsp/dec_clip_tables.c"
    "${LIBWEBP_ROOT}/src/dsp/dec_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/dec_sse41.c"
    "${LIBWEBP_ROOT}/src/dsp/filters.c"
    "${LIBWEBP_ROOT}/src/dsp/filters_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/lossless.c"
    "${LIBWEBP_ROOT}/src/dsp/lossless_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/lossless_sse41.c"
    "${LIBWEBP_ROOT}/src/dsp/rescaler.c"
    "${LIBWEBP_ROOT}/src/dsp/rescaler_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/upsampling.c"
    "${LIBWEBP_ROOT}/src/dsp/upsampling_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/upsampling_sse41.c"
    "${LIBWEBP_ROOT}/src/dsp/yuv.c"
    "${LIBWEBP_ROOT}/src/dsp/yuv_sse2.c"
    "${LIBWEBP_ROOT}/src/dsp/yuv_sse41.c"
    "${LIBWEBP_ROOT}/src/utils/bit_reader_utils.c"
    "${LIBWEBP_ROOT}/src/utils/color_cache_utils.c"
    "${LIBWEBP_ROOT}/src/utils/filters_utils.c"
    "${LIBWEBP_ROOT}/src/utils/huffman_utils.c"
    "${LIBWEBP_ROOT}/src/utils/quant_levels_dec_utils.c"
    "${LIBWEBP_ROOT}/src/utils/rescaler_utils.c"
    "${LIBWEBP_ROOT}/src/utils/random_utils.c"
    "${LIBWEBP_ROOT}/src/utils/thread_utils.c"
    "${LIBWEBP_ROOT}/src/utils/utils.c")
set(TJS_CONV_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/base/win32/cp932_uni.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/base/win32/uni_cp932.cpp")
file(GLOB_RECURSE NASM_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/core/*.nas")
set(NASM_OBJECTS)
set(NASM_OBJ_DIR "${CMAKE_CURRENT_BINARY_DIR}/nasm")
foreach(nas ${NASM_SOURCES})
    get_filename_component(nas_name "${nas}" NAME_WE)
    get_filename_component(nas_dir "${nas}" DIRECTORY)
    set(nasm_obj "${NASM_OBJ_DIR}/${nas_name}.obj")
    add_custom_command(
        OUTPUT "${nasm_obj}"
        COMMAND "${NASM}" -f win32 -I "${nas_dir}\\" -o "${nasm_obj}" "${nas}"
        DEPENDS "${nas}"
        COMMENT "NASM ${nas_name}")
    list(APPEND NASM_OBJECTS "${nasm_obj}")
endforeach()
set_source_files_properties(${NASM_OBJECTS} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
add_library(KrkrEngine32 SHARED ${CORE_SOURCES} ${BOOST_REGEX_SOURCES} ${ONIG_SOURCES} ${TJS_CONV_SOURCES} ${NASM_OBJECTS} ${LIBWEBP_SOURCES})
set_target_properties(KrkrEngine32 PROPERTIES PREFIX "" OUTPUT_NAME "KrkrEngine32")
target_link_options(KrkrEngine32 PRIVATE "/DEBUG" "/MAP:${CMAKE_BINARY_DIR}/KrkrEngine32.map")

target_compile_options(KrkrEngine32 PRIVATE
    /source-charset:utf-8
    /execution-charset:.932
    /MP
    /W3
    /wd4996
    /wd4819)
target_compile_definitions(KrkrEngine32 PRIVATE
    TVP_ENGINE_DLL
    __WIN32__ WIN32
    TJS_SUPPORT_VCL
    TJS_TEXT_OUT_CRLF
    TJS_JP_LOCALIZED
    TJS_NO_DEBUG_PROFILE_TIME
    TVP_NO_CHECK_WIDE_CHAR_SIZE
    TVP_SUPPORT_KPI
    TVP_SUPPORT_OLD_WAVEUNPACKER
    TVP_ENVIRON
    DELAYIMP_INSECURE_WRITABLE_HOOKS
    BOOST_REGEX_NO_LIB
    ONIG_EXTERN=extern
    __USE_OLD_RW_STL
    TJS_DEBUG_DUMP_STRING
    _CRT_SECURE_NO_WARNINGS
    NOMINMAX
    BOOST_ALL_NO_LIB)

set(ENGINE_INCLUDE_DIRS
    "${CR}/VS2005"
    "${CR}/VS2005/my_vcl"
    "${CR}"
    "${CORE}/environ"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tools/win32/krdevui"
    "${CORE}/msg/win32"
    "${CORE}/msg"
    "${CORE}/sound/win32"
    "${CORE}/sound"
    "${CORE}/base/win32"
    "${CORE}/base"
    "${CORE}/utils/win32"
    "${CORE}/utils"
    "${CORE}/visual/IA32"
    "${CORE}/visual/win32"
    "${CORE}/visual"
    "${CORE}/tjs2"
    "${CORE}"
    "${BOOST_ROOT}"
    "${ONIG_ROOT}"
    "${ONIG_ROOT}/src"
    "${LIBWEBP_ROOT}"
    "${LIBWEBP_ROOT}/src"
    "${WX_ROOT}/lib/vc_lib/msw"
    "${WX_ROOT}/include"
    "${WX_ROOT}/src/jpeg"
    "${WX_ROOT}/src/png"
    "${WX_ROOT}/src/zlib"
    "${WX_ROOT}/src/expat/lib"
    "${WX_ROOT}/src"
    "${BOOST_ROOT}")
# Put Boost headers and wx first, then engine headers.
set(ENGINE_INCLUDE_DIRS "${BOOST_ROOT}" "${WX_ROOT}/include" "${WX_ROOT}/lib/vc_lib/msw"
    "${WX_ROOT}/src/jpeg" "${WX_ROOT}/src/png" "${WX_ROOT}/src/zlib"
    ${ENGINE_INCLUDE_DIRS})
target_include_directories(KrkrEngine32 PRIVATE ${ENGINE_INCLUDE_DIRS})

target_link_directories(KrkrEngine32 PRIVATE "${WX_ROOT}/lib/vc_lib")
target_link_libraries(KrkrEngine32 PRIVATE
    wxmsw28_core wxbase28 wxtiff wxjpeg wxpng wxzlib wxregex wxexpat
    version vfw32 ddraw dxguid winmm comctl32 rpcrt4 wsock32 odbc32 delayimp imm32 dbghelp)
