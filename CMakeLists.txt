cmake_minimum_required(VERSION 3.28)
project(Chamemoleon C CXX)

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()

# ほかから取り込んだものにも付ける、安全性とデバッグ情報の設定
function(harden target)
	set_target_properties(${target} PROPERTIES
		MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
		MSVC_DEBUG_INFORMATION_FORMAT Embedded)
	if(MSVC)
		target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:/utf-8;/sdl;/guard:cf;/MP>")
	endif()
endfunction()

# 自前のコードの設定
function(chamemoleon_options target)
	harden(${target})
	target_compile_features(${target} PRIVATE cxx_std_20)
	set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
	if(WIN32)
		target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX)
	endif()
	if(MSVC)
		target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive->")
		# /PDBALTPATH は、ビルドしたフォルダーの名前をexeに残さないため
		target_link_options(${target} PRIVATE
			/DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT /guard:cf /DEPENDENTLOADFLAG:0x800
			/DEBUG /PDBALTPATH:${target}.pdb /INCREMENTAL:NO "$<$<NOT:$<CONFIG:Debug>>:/OPT:REF;/OPT:ICF>")
	else()
		target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra>")
	endif()
	if(MINGW)
		target_link_options(${target} PRIVATE -static $<$<CONFIG:Release>:-s>)
	endif()
endfunction()

# 正規表現
include(FetchContent)
set(BUILD_SHARED_LIBS OFF)
set(PCRE2_BUILD_TESTS OFF)
set(PCRE2_BUILD_PCRE2GREP OFF)
set(PCRE2_SUPPORT_JIT OFF)
set(PCRE2_SHOW_REPORT OFF)
FetchContent_Declare(pcre2
	GIT_REPOSITORY https://github.com/PCRE2Project/pcre2.git
	GIT_TAG 0553d50c83f3862d5100518110f83ff7f7fe3e49	# pcre2-10.50
	GIT_SUBMODULES ""	# JITの部品。使わない
	EXCLUDE_FROM_ALL SYSTEM)
FetchContent_MakeAvailable(pcre2)
harden(pcre2-8-static)

# 画面にもOSにも依存しない計算
file(GLOB core_sources CONFIGURE_DEPENDS src/core/*.cpp)
add_library(core STATIC ${core_sources})
chamemoleon_options(core)
target_include_directories(core PUBLIC src)
target_link_libraries(core PRIVATE pcre2-8-static)

if(WIN32)
	file(GLOB scintilla_sources CONFIGURE_DEPENDS third_party/scintilla/src/*.cxx third_party/scintilla/win32/*.cxx)
	list(FILTER scintilla_sources EXCLUDE REGEX "/ScintillaDLL\\.cxx$")
	add_library(scintilla STATIC ${scintilla_sources})
	harden(scintilla)
	target_compile_features(scintilla PRIVATE cxx_std_17)
	target_compile_options(scintilla PRIVATE $<IF:$<BOOL:${MSVC}>,/W0,-w>)
	target_compile_definitions(scintilla PUBLIC STATIC_BUILD PRIVATE UNICODE _UNICODE)
	target_include_directories(scintilla SYSTEM PUBLIC third_party/scintilla/include PRIVATE third_party/scintilla/src)
	target_link_libraries(scintilla PUBLIC gdi32 imm32 ole32 oleaut32 uuid advapi32)

	file(GLOB app_sources CONFIGURE_DEPENDS src/app/*.cpp)
	list(FILTER app_sources EXCLUDE REGEX "/main\\.cpp$")
	add_library(app STATIC ${app_sources})
	chamemoleon_options(app)
	target_link_libraries(app PUBLIC core scintilla gdi32 dwmapi d2d1 dwrite)

	# マニフェスト、アイコン、説明を入れる
	set_source_files_properties(src/app/Chamemoleon.rc PROPERTIES
		OBJECT_DEPENDS "${PROJECT_SOURCE_DIR}/src/app/Chamemoleon.manifest;${PROJECT_SOURCE_DIR}/assets/app.ico")
	function(add_resources target)
		target_sources(${target} PRIVATE src/app/Chamemoleon.rc)
		if(MSVC)
			# マニフェストはリソースに入れてある。リンカーにも作らせると重なる
			target_link_options(${target} PRIVATE /MANIFEST:NO)
		endif()
	endfunction()

	add_executable(Chamemoleon WIN32 src/app/main.cpp)
	chamemoleon_options(Chamemoleon)
	target_link_options(Chamemoleon PRIVATE $<$<BOOL:${MINGW}>:-municode>)
	add_resources(Chamemoleon)
	target_link_libraries(Chamemoleon PRIVATE app)
endif()

# ここから下は、ほかのプロジェクトから取り込まれたときは要らない
if(NOT PROJECT_IS_TOP_LEVEL)
	return()
endif()

set(DOCTEST_WITH_MAIN_IN_STATIC_LIB OFF)
set(DOCTEST_NO_INSTALL ON)
FetchContent_Declare(doctest
	GIT_REPOSITORY https://github.com/doctest/doctest.git
	GIT_TAG 1da23a3e8119ec5cce4f9388e91b065e20bf06f5	# v2.4.12
	EXCLUDE_FROM_ALL SYSTEM)
FetchContent_MakeAvailable(doctest)

enable_testing()

add_executable(auto_scroll_test tests/auto_scroll_test.cpp)
add_executable(replace_rules_test tests/replace_rules_test.cpp)
target_link_libraries(replace_rules_test PRIVATE pcre2-8-static)
foreach(test auto_scroll_test replace_rules_test)
	chamemoleon_options(${test})
	target_include_directories(${test} PRIVATE src)
	add_test(NAME ${test} COMMAND ${test})
endforeach()

# doctestを使うテスト
function(add_doctest name)
	add_executable(${name} tests/${name}.cpp)
	chamemoleon_options(${name})
	target_link_libraries(${name} PRIVATE doctest::doctest ${ARGN})
	add_test(NAME ${name} COMMAND ${name})
endfunction()

add_doctest(text_codec_test core)
add_doctest(tab_layout_test core)
add_doctest(search_test core pcre2-8-static)
add_doctest(find_layout_test core)
add_doctest(panel_layout_test core)
add_doctest(ini_test core)
add_doctest(key_name_test core)

if(WIN32)
	# 本物の窓を作るテスト。拡大率などの扱いが変わらないよう、本体と同じマニフェストを入れる
	foreach(test document_test scroller_test parts_test find_bar_test finder_test window_test)
		add_doctest(${test} app)
		add_resources(${test})
		set_tests_properties(${test} PROPERTIES TIMEOUT 240)
	endforeach()

	add_executable(capture_test WIN32 tests/capture_test.cpp)
	chamemoleon_options(capture_test)
	target_link_libraries(capture_test PRIVATE app d3d11 dxgi)
	add_test(NAME capture_test COMMAND capture_test)
	# 画面全体を撮るので、ほかのテストの窓と重ねない。77は、隠す機能や画面がなく、調べられないとき
	set_tests_properties(capture_test PROPERTIES RUN_SERIAL ON SKIP_RETURN_CODE 77 TIMEOUT 300)
endif()
