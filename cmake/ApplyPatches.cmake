# Applies each patch in PATCHES (separated by "|") to the working directory,
# skipping one that is already applied: FetchContent re-runs the patch step on
# the extracted source whenever the patch list changes, and a second
# `patch --forward` of an applied patch fails the configure.
string(REPLACE "|" ";" patch_list "${PATCHES}")
foreach(patch_file IN LISTS patch_list)
  execute_process(COMMAND patch -p1 -R --dry-run --silent -i "${patch_file}"
                  RESULT_VARIABLE already_applied OUTPUT_QUIET ERROR_QUIET)
  if(already_applied EQUAL 0)
    continue()
  endif()
  execute_process(COMMAND patch -p1 --forward --silent -i "${patch_file}" RESULT_VARIABLE applied)
  if(NOT applied EQUAL 0)
    message(FATAL_ERROR "${patch_file} does not apply")
  endif()
endforeach()
