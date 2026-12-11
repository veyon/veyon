if(NOT VEYON_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
	message(FATAL_ERROR "Set VEYON_VERSION to the exact release used by the SDK, e.g. 4.11.7")
endif()

foreach(required_variable VEYON_SRC VEYON_WIN QT_HEADERS QT_MKSPEC QT_HOST_TOOLS QCA_HEADERS)
	if(NOT DEFINED ${required_variable} OR "${${required_variable}}" STREQUAL "")
		message(FATAL_ERROR "${required_variable} is required")
	endif()
endforeach()

foreach(required_file
	"${VEYON_SRC}/core/src/VeyonCore.h"
	"${VEYON_SRC}/cmake/modules/BuildVeyonPlugin.cmake"
	"${VEYON_SRC}/cmake/modules/VeyonPluginBuildVersion.cpp.in"
	"${VEYON_WIN}/veyon-core.dll"
	"${VEYON_WIN}/Qt6Core.dll"
	"${VEYON_WIN}/Qt6Gui.dll"
	"${VEYON_WIN}/Qt6Widgets.dll"
	"${VEYON_WIN}/Qt6Network.dll"
	"${QT_HEADERS}/QtCore/qobject.h"
	"${QT_MKSPEC}/qplatformdefs.h"
	"${QT_HOST_TOOLS}/moc"
	"${QT_HOST_TOOLS}/rcc"
	"${QCA_HEADERS}/QtCrypto/qca.h")
	if(NOT EXISTS "${required_file}")
		message(FATAL_ERROR "Missing Veyon SDK file: ${required_file}")
	endif()
endforeach()

find_package(Git REQUIRED)
execute_process(
	COMMAND "${GIT_EXECUTABLE}" -C "${VEYON_SRC}" describe --tags --exact-match
	OUTPUT_VARIABLE VEYON_SOURCE_TAG
	OUTPUT_STRIP_TRAILING_WHITESPACE
	RESULT_VARIABLE VEYON_SOURCE_TAG_RESULT)
if(NOT VEYON_SOURCE_TAG_RESULT EQUAL 0)
	message(FATAL_ERROR "VEYON_SRC must be an exact Veyon release checkout")
endif()
string(REGEX REPLACE "^v" "" VEYON_SOURCE_VERSION "${VEYON_SOURCE_TAG}")
if(NOT VEYON_SOURCE_VERSION STREQUAL VEYON_VERSION)
	message(FATAL_ERROR "VEYON_VERSION ${VEYON_VERSION} does not match SDK source ${VEYON_SOURCE_TAG}")
endif()

string(REPLACE "." ";" VEYON_VERSION_PARTS "${VEYON_VERSION}")
list(GET VEYON_VERSION_PARTS 0 VERSION_MAJOR)
list(GET VEYON_VERSION_PARTS 1 VERSION_MINOR)
list(GET VEYON_VERSION_PARTS 2 VERSION_PATCH)
set(VERSION_BUILD 0)
set(VERSION_STRING "${VEYON_VERSION}")
set(VEYON_BUILD_WINDOWS TRUE)

set(CMAKE_MODULE_PATH "${VEYON_SRC}/cmake/modules" ${CMAKE_MODULE_PATH})

function(import_veyon_dll target_name filename)
	if(NOT EXISTS "${VEYON_WIN}/${filename}")
		message(FATAL_ERROR "Missing Veyon runtime library: ${VEYON_WIN}/${filename}")
	endif()

	add_library(${target_name} UNKNOWN IMPORTED GLOBAL)
	set_target_properties(${target_name} PROPERTIES IMPORTED_LOCATION "${VEYON_WIN}/${filename}")
endfunction()

function(import_qt_module module_name)
	string(TOUPPER "${module_name}" module_uppercase)
	import_veyon_dll("Qt6::${module_name}" "Qt6${module_name}.dll")
	set_target_properties("Qt6::${module_name}" PROPERTIES
		INTERFACE_INCLUDE_DIRECTORIES
			"${QT_HEADERS};${QT_HEADERS}/Qt${module_name};${QT_MKSPEC}"
		INTERFACE_COMPILE_DEFINITIONS "QT_${module_uppercase}_LIB")
endfunction()

import_veyon_dll(veyon-core "veyon-core.dll")
import_qt_module(Core)
import_qt_module(Gui)
import_qt_module(Widgets)
import_qt_module(Network)

set_target_properties(veyon-core PROPERTIES
	INTERFACE_INCLUDE_DIRECTORIES "${VEYON_SRC}/core/src;${QT_HEADERS};${QT_MKSPEC};${QCA_HEADERS}/QtCrypto")

include(BuildVeyonPlugin)

set(SCREENRECORDER_MOC_HEADERS
	ScreenRecorderFeaturePlugin.h
	ScreenRecorderConfigurationPage.h
	ScreenRecordingSession.h
	VideoEncoder.h)

set(SCREENRECORDER_MOC_DEFINITIONS
	WIN32 WIN64 _WIN64 UNICODE _UNICODE _ENABLE_EXTENDED_ALIGNED_STORAGE MINGW_HAS_SECURE_API=1
	QT_NO_DEBUG QT_CORE_LIB QT_GUI_LIB QT_WIDGETS_LIB QT_NETWORK_LIB QT_PLUGIN
	QT_DEPRECATED_WARNINGS QT_DISABLE_DEPRECATED_BEFORE=0x050e00
	QT_NO_CAST_FROM_ASCII QT_NO_CAST_TO_ASCII QT_NO_CAST_FROM_BYTEARRAY QT_NO_KEYWORDS
	QT_NO_NARROWING_CONVERSIONS_IN_CONNECT QT_USE_QSTRINGBUILDER QT_STRICT_ITERATORS)

set(SCREENRECORDER_MOC_INCLUDE_DIRECTORIES
	"${CMAKE_CURRENT_BINARY_DIR}"
	"${CMAKE_CURRENT_SOURCE_DIR}"
	"${VEYON_SRC}/core/src"
	"${QT_HEADERS}"
	"${QT_HEADERS}/QtCore"
	"${QT_HEADERS}/QtGui"
	"${QT_HEADERS}/QtWidgets"
	"${QT_HEADERS}/QtNetwork"
	"${QT_MKSPEC}"
	"${QCA_HEADERS}/QtCrypto")

set(SCREENRECORDER_MOC_ARGUMENTS)
foreach(definition IN LISTS SCREENRECORDER_MOC_DEFINITIONS)
	list(APPEND SCREENRECORDER_MOC_ARGUMENTS "-D${definition}")
endforeach()
foreach(include_directory IN LISTS SCREENRECORDER_MOC_INCLUDE_DIRECTORIES)
	list(APPEND SCREENRECORDER_MOC_ARGUMENTS "-I${include_directory}")
endforeach()

set(MOC_PREDEFINITIONS "${CMAKE_CURRENT_BINARY_DIR}/moc_predefs.h")
execute_process(
	COMMAND "${CMAKE_CXX_COMPILER}" -dM -E -x c++ /dev/null
	OUTPUT_FILE "${MOC_PREDEFINITIONS}"
	RESULT_VARIABLE MOC_PREDEFINITIONS_RESULT
	ERROR_VARIABLE MOC_PREDEFINITIONS_ERROR)
if(NOT MOC_PREDEFINITIONS_RESULT EQUAL 0)
	message(FATAL_ERROR "Could not query C++ compiler definitions for moc: ${MOC_PREDEFINITIONS_ERROR}")
endif()

set(SCREENRECORDER_GENERATED_SOURCES)
foreach(header IN LISTS SCREENRECORDER_MOC_HEADERS)
	get_filename_component(header_name "${header}" NAME_WE)
	set(moc_source "${CMAKE_CURRENT_BINARY_DIR}/moc_${header_name}.cpp")
	add_custom_command(
		OUTPUT "${moc_source}"
		COMMAND "${QT_HOST_TOOLS}/moc" ${SCREENRECORDER_MOC_ARGUMENTS}
			--include "${MOC_PREDEFINITIONS}"
			"${CMAKE_CURRENT_SOURCE_DIR}/${header}"
			-o "${moc_source}"
		DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${header}" "${MOC_PREDEFINITIONS}"
		VERBATIM)
	list(APPEND SCREENRECORDER_GENERATED_SOURCES "${moc_source}")
endforeach()

set(SCREENRECORDER_RCC_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/qrc_screenrecorder.cpp")
add_custom_command(
	OUTPUT "${SCREENRECORDER_RCC_SOURCE}"
	COMMAND "${QT_HOST_TOOLS}/rcc" --name screenrecorder
		"${CMAKE_CURRENT_SOURCE_DIR}/screenrecorder.qrc"
		-o "${SCREENRECORDER_RCC_SOURCE}"
	DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/screenrecorder.qrc"
	VERBATIM)

list(REMOVE_ITEM SCREENRECORDER_SOURCES screenrecorder.qrc)
list(APPEND SCREENRECORDER_SOURCES ${SCREENRECORDER_GENERATED_SOURCES} "${SCREENRECORDER_RCC_SOURCE}")

build_veyon_plugin(screenrecorder
	NAME ScreenRecorder
	SOURCES ${SCREENRECORDER_SOURCES})

target_compile_definitions(screenrecorder PRIVATE
	WIN32 WIN64 _WIN64 UNICODE _UNICODE _ENABLE_EXTENDED_ALIGNED_STORAGE MINGW_HAS_SECURE_API=1 QT_NO_DEBUG QT_PLUGIN)
target_compile_options(screenrecorder PRIVATE -fno-exceptions -Wno-attributes)
target_link_options(screenrecorder PRIVATE -Wl,--enable-auto-import -s)
target_include_directories(screenrecorder PRIVATE "${QCA_HEADERS}/QtCrypto")
target_link_libraries(screenrecorder PRIVATE Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network wtsapi32 advapi32)

set(SCREENRECORDER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/dist" CACHE PATH "Directory for screenrecorder.dll")
set_target_properties(screenrecorder PROPERTIES
	LIBRARY_OUTPUT_DIRECTORY "${SCREENRECORDER_OUTPUT_DIR}"
	RUNTIME_OUTPUT_DIRECTORY "${SCREENRECORDER_OUTPUT_DIR}")
