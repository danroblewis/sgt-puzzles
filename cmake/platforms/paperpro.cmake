# reMarkable Paper Pro front end (paperpro/): one binary holding every
# puzzle, drawing with QPainter into an AppLoad "qtfb" shared-memory
# framebuffer. Selected with -DPUZZLES_PAPERPRO=ON.

enable_language(CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(Qt6 REQUIRED COMPONENTS Gui)

set(platform_common_sources printing.c)
set(platform_gui_libs)
set(platform_libs -lm)

set(build_individual_puzzles FALSE)
set(build_cli_programs FALSE)
set(build_gui_programs FALSE)

function(get_platform_puzzle_extra_source_files OUTVAR NAME AUXILIARY)
  set(${OUTVAR} PARENT_SCOPE)
endfunction()

function(set_platform_gui_target_properties TARGET)
endfunction()

function(set_platform_puzzle_target_properties NAME TARGET)
endfunction()

function(build_platform_extras)
  write_generated_games_header()

  # A table of each puzzle's display name and one-line objective, from
  # the puzzle() calls in CMakeLists.txt, for the on-screen picker.
  set(info ${generated_include_dir}/paperpro-info.h)
  file(WRITE ${info}.pre "")
  foreach(name ${puzzle_names})
    set(obj "${objective_${name}}")
    string(REPLACE "\\" "\\\\" obj "${obj}")
    string(REPLACE "\"" "\\\"" obj "${obj}")
    file(APPEND ${info}.pre
      "{ &${name}, \"${displayname_${name}}\", \"${obj}\" },\n")
  endforeach()
  configure_file(${info}.pre ${info} COPYONLY)

  add_executable(puzzles
    paperpro/paperpro.cpp paperpro/qtfb.cpp list.c ${puzzle_sources})
  target_compile_definitions(puzzles PRIVATE COMBINED)
  target_include_directories(puzzles PRIVATE
    ${generated_include_dir} ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(puzzles common Qt6::Gui ${platform_libs})
endfunction()
