cmake_minimum_required(VERSION 3.20)
project(cell_sentinel_host C)

# Native host build of the portable modules. Sources are found by glob, so adding a file needs no edit here:
#   components/<name>/src/*.c      static library cs_<name>
#   components/<name>/include      on every target's include path
#   host/tests/<name>[_x]_test.c   one executable and one ctest entry each
#   host/tools/<name>_x.c          one executable each, not a test
# A test or tool is linked with every module library. Its file name starts with the module it belongs to.
# CS_ONLY (environment, comma-separated module names) limits the build to those modules and their tests,
# so that unfinished files of another module cannot break it. Unset: everything.

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
enable_testing()

if(MSVC)
  add_compile_options(/W4 /WX /utf-8)
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wundef -Werror)
endif()

get_filename_component(CS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
string(REPLACE "," ";" cs_only "$ENV{CS_ONLY}")

# Is module <name> selected?
function(cs_selected name out)
  if(NOT cs_only OR name IN_LIST cs_only)
    set(${out} TRUE PARENT_SCOPE)
  else()
    set(${out} FALSE PARENT_SCOPE)
  endif()
endfunction()

file(GLOB cs_module_dirs CONFIGURE_DEPENDS "${CS_ROOT}/components/*")
set(cs_modules "")
set(cs_includes "")
foreach(dir IN LISTS cs_module_dirs)
  if(IS_DIRECTORY "${dir}")
    get_filename_component(name "${dir}" NAME)
    list(APPEND cs_modules "${name}")
    list(APPEND cs_includes "${dir}/include")
  endif()
endforeach()

set(cs_libs "")
foreach(name IN LISTS cs_modules)
  cs_selected("${name}" wanted)
  file(GLOB srcs CONFIGURE_DEPENDS "${CS_ROOT}/components/${name}/src/*.c")
  if(wanted AND srcs)
    add_library(cs_${name} STATIC ${srcs})
    target_include_directories(cs_${name} PUBLIC ${cs_includes})
    list(APPEND cs_libs cs_${name})
  endif()
endforeach()

# cell_record is the base module: the others may call it, so it links after them.
if(TARGET cs_cell_record)
  foreach(lib IN LISTS cs_libs)
    if(NOT lib STREQUAL "cs_cell_record")
      target_link_libraries(${lib} PUBLIC cs_cell_record)
    endif()
  endforeach()
endif()

# The module that owns a file: the longest module name that prefixes "<file>_". Empty if none.
function(cs_owner file_name out)
  set(best "")
  foreach(name IN LISTS cs_modules)
    string(FIND "${file_name}_" "${name}_" at)
    string(LENGTH "${name}" len)
    string(LENGTH "${best}" best_len)
    if(at EQUAL 0 AND len GREATER best_len)
      set(best "${name}")
    endif()
  endforeach()
  set(${out} "${best}" PARENT_SCOPE)
endfunction()

function(cs_add_program src is_test)
  get_filename_component(prog "${src}" NAME_WE)
  cs_owner("${prog}" owner)
  if(cs_only AND NOT owner IN_LIST cs_only)
    return()
  endif()
  # A tool reads and writes frames: it needs the codec library.
  if(NOT is_test AND NOT TARGET cs_cell_record)
    message(STATUS "skipping ${prog}: cell_record is not part of this build")
    return()
  endif()
  add_executable(${prog} "${src}")
  target_include_directories(${prog} PRIVATE ${cs_includes})
  target_compile_definitions(${prog} PRIVATE "CS_REPO_DIR=\"${CS_ROOT}\"")
  target_link_libraries(${prog} PRIVATE ${cs_libs})
  if(NOT MSVC)
    target_link_libraries(${prog} PRIVATE m)
  endif()
  if(is_test)
    add_test(NAME ${prog} COMMAND ${prog})
    set_tests_properties(${prog} PROPERTIES TIMEOUT 120)
  endif()
endfunction()

file(GLOB cs_tests CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tests/*_test.c")
foreach(src IN LISTS cs_tests)
  cs_add_program("${src}" TRUE)
endforeach()

file(GLOB cs_tools CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/*.c")
foreach(src IN LISTS cs_tools)
  cs_add_program("${src}" FALSE)
endforeach()
