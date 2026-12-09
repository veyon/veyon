include(CreateTranslations)
include(ImportQtTranslations)

file(GLOB veyon_translations ${CMAKE_CURRENT_SOURCE_DIR}/*.ts)
# only Veyon's own components: never files which just happen to be in the source tree (e.g. other
# repositories, notes or build directories)
set(veyon_source_dirs cli configurator core crypto helpers master plugins server service tests worker)
set(veyon_sources)
foreach(veyon_source_dir ${veyon_source_dirs})
	file(GLOB_RECURSE veyon_dir_sources
		${CMAKE_SOURCE_DIR}/${veyon_source_dir}/*.cpp
		${CMAKE_SOURCE_DIR}/${veyon_source_dir}/*.h
		${CMAKE_SOURCE_DIR}/${veyon_source_dir}/*.ui
		${CMAKE_SOURCE_DIR}/${veyon_source_dir}/*.qml)
	list(APPEND veyon_sources ${veyon_dir_sources})
endforeach()

create_translations(veyon "${veyon_translations}" "${veyon_sources}")
import_qt_translations()
