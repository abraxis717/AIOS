# Reproducible qualification runner. Needs only CMake, a C compiler and git.
#
#   cmake -DPHASE=AIOS_LOCAL -DOUT=receipt.json [-DWORK=build-qual] \
#         -P qualification/qualify.cmake
#
# Each arm is a fresh configure/build/test of the current tree. Verbose logs stay
# in ${WORK}/logs; the receipt records results, counts and source hashes.
cmake_minimum_required(VERSION 3.19)

get_filename_component(ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT DEFINED PHASE)
  set(PHASE "AIOS_S3_S6_RUNTIME_CONSOLIDATION")
endif()
if(NOT DEFINED WORK)
  set(WORK "${ROOT}/build-qual")
endif()
if(NOT DEFINED OUT)
  set(OUT "${WORK}/receipt.json")
endif()
# Bounds for one arm and for one binary under Valgrind, in seconds. Reaching one
# is a failure, never a pass.
if(NOT DEFINED ARM_TIMEOUT)
  set(ARM_TIMEOUT 900)
endif()
if(NOT DEFINED VALGRIND_TIMEOUT)
  set(VALGRIND_TIMEOUT 600)
endif()
get_filename_component(WORK "${WORK}" ABSOLUTE)
get_filename_component(OUT "${OUT}" ABSOLUTE)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/logs")

include("${CMAKE_CURRENT_LIST_DIR}/failure.cmake")

function(json_string out value)
  string(REPLACE "\\" "\\\\" v "${value}")
  string(REPLACE "\"" "\\\"" v "${v}")
  string(REPLACE "\n" "\\n" v "${v}")
  string(REPLACE "\t" " " v "${v}")
  set(${out} "\"${v}\"" PARENT_SCOPE)
endfunction()

execute_process(COMMAND uname -s OUTPUT_VARIABLE host_os OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND uname -r OUTPUT_VARIABLE host_release OUTPUT_STRIP_TRAILING_WHITESPACE)
if(CMAKE_HOST_APPLE)
  execute_process(COMMAND uname -m OUTPUT_VARIABLE host_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
  execute_process(COMMAND sw_vers -productVersion OUTPUT_VARIABLE distro OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(distro "macOS ${distro}")
else()
  execute_process(COMMAND uname -m OUTPUT_VARIABLE host_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
  set(distro "unknown")
  if(EXISTS /etc/os-release)
    file(STRINGS /etc/os-release line REGEX "^PRETTY_NAME=")
    string(REGEX REPLACE "^PRETTY_NAME=\"?([^\"]*)\"?$" "\\1" distro "${line}")
  endif()
endif()
set(platform "${host_os} ${host_arch}; ${distro}; kernel ${host_release}")

# --- source identity -------------------------------------------------------
execute_process(COMMAND git -C "${ROOT}" rev-parse HEAD
  OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  set(head "unavailable")
endif()
execute_process(COMMAND git -C "${ROOT}" status --porcelain -- . ":(exclude)qualification/*_receipt.json"
  OUTPUT_VARIABLE dirty OUTPUT_STRIP_TRAILING_WHITESPACE)
if(dirty STREQUAL "")
  set(tree_clean "true")
else()
  set(tree_clean "false")
endif()
# Tracked and new (not ignored) files: the manifest describes what was built.
execute_process(COMMAND git -C "${ROOT}" ls-files --cached --others --exclude-standard
  OUTPUT_VARIABLE tracked OUTPUT_STRIP_TRAILING_WHITESPACE)
string(REPLACE "\n" ";" tracked "${tracked}")
list(SORT tracked)
set(manifest "")
set(buildable "")
set(hash_json "")
foreach(path IN LISTS tracked)
  # Receipts cannot hash themselves.
  if(path MATCHES "^qualification/.*_receipt\\.json$" OR NOT EXISTS "${ROOT}/${path}")
    continue()
  endif()
  file(SHA256 "${ROOT}/${path}" digest)
  string(APPEND manifest "${digest}  ${path}\n")
  # Unchanged by edits to documentation, the desktop and the distribution, which
  # cannot change what is built here.
  if(NOT path MATCHES "^(docs/|README\\.md$|CLAUDE\\.md$|desktop/|distribution/|Makefile$|config/defaults/|config/presets/|config/schemas/(desktop|metro|chat)|\\.github/workflows/(desktop|image))")
    string(APPEND buildable "${digest}  ${path}\n")
  endif()
  string(APPEND hash_json "    \"${path}\": \"${digest}\",\n")
endforeach()
string(SHA256 manifest_digest "${manifest}")
string(SHA256 buildable_digest "${buildable}")
string(REGEX REPLACE ",\n$" "\n" hash_json "${hash_json}")
file(WRITE "${WORK}/logs/source_manifest.sha256" "${manifest}")

# --- arms ------------------------------------------------------------------
# name | compiler | build type | sanitizer flags
set(arms "")
if(CMAKE_HOST_APPLE)
  find_program(CLANG clang)
  list(APPEND arms
    "appleclang-release|${CLANG}|Release|"
    "appleclang-debug|${CLANG}|Debug|"
    "appleclang-asan-ubsan|${CLANG}|Debug|address,undefined"
    "appleclang-tsan|${CLANG}|Debug|thread")
  set(na_arms "gcc (macOS gcc is an AppleClang alias)" "valgrind (unsupported on macOS)")
  set(blocked_arms "")
else()
  find_program(GCC gcc)
  find_program(CLANG clang)
  set(na_arms "")
  set(blocked_arms "")
  foreach(cc IN ITEMS gcc clang)
    string(TOUPPER ${cc} var)
    if(${var})
      list(APPEND arms
        "${cc}-release|${${var}}|Release|"
        "${cc}-debug|${${var}}|Debug|"
        "${cc}-asan-ubsan|${${var}}|Debug|address,undefined"
        "${cc}-tsan|${${var}}|Debug|thread")
    else()
      list(APPEND blocked_arms "${cc} (compiler not found)")
    endif()
  endforeach()
endif()

set(arm_json "")
set(summary "")
set(overall "PASS")
set(total_assertions 0)

function(record_output arm text)
  set(suites "")
  set(concurrency "")
  set(timing "")
  set(counters "")
  set(assertions 0)
  string(REPLACE ";" "," text "${text}")
  string(REPLACE "\n" ";" lines "${text}")
  foreach(line IN LISTS lines)
    if(line MATCHES "SUITE=([a-z0-9_]+) ASSERTIONS=([0-9]+) RESULT=PASS")
      string(APPEND suites "\"${CMAKE_MATCH_1}\": ${CMAKE_MATCH_2}, ")
      math(EXPR assertions "${assertions} + ${CMAKE_MATCH_2}")
    elseif(line MATCHES "AIOS_SUBSTRATE=PASS checks=([0-9]+)")
      string(APPEND suites "\"substrate_s0\": ${CMAKE_MATCH_1}, ")
      math(EXPR assertions "${assertions} + ${CMAKE_MATCH_1}")
    elseif(line MATCHES "CONCURRENCY_ARM=([a-z0-9_]+) RESULT=PASS ?(.*)$")
      set(name "${CMAKE_MATCH_1}")
      json_string(arm_counts "${CMAKE_MATCH_2}")
      string(APPEND concurrency "{\"name\": \"${name}\", \"counters\": ${arm_counts}}, ")
    elseif(line MATCHES "COUNTERS ([a-z0-9_]+) (.*)$")
      set(name "${CMAKE_MATCH_1}")
      json_string(values "${CMAKE_MATCH_2}")
      string(APPEND counters "\"${name}\": ${values}, ")
    elseif(line MATCHES "HOST (pressure=.*)$")
      json_string(values "${CMAKE_MATCH_1}")
      string(APPEND counters "\"host\": ${values}, ")
    elseif(line MATCHES "TIMING name=([a-z0-9_]+) n=([0-9]+) p50_ns=([0-9]+) p95_ns=([0-9]+) p99_ns=([0-9]+)")
      string(APPEND timing "{\"name\": \"${CMAKE_MATCH_1}\", \"n\": ${CMAKE_MATCH_2}, \"p50_ns\": ${CMAKE_MATCH_3}, \"p95_ns\": ${CMAKE_MATCH_4}, \"p99_ns\": ${CMAKE_MATCH_5}}, ")
    endif()
  endforeach()
  foreach(v suites concurrency timing counters)
    string(REGEX REPLACE ", $" "" ${v} "${${v}}")
  endforeach()
  set(ARM_SUITES "{${suites}}" PARENT_SCOPE)
  set(ARM_CONCURRENCY "[${concurrency}]" PARENT_SCOPE)
  set(ARM_TIMING "[${timing}]" PARENT_SCOPE)
  set(ARM_COUNTERS "{${counters}}" PARENT_SCOPE)
  set(ARM_ASSERTIONS "${assertions}" PARENT_SCOPE)
endfunction()

foreach(spec IN LISTS arms)
  string(REPLACE "|" ";" f "${spec};end")
  list(GET f 0 name)
  list(GET f 1 cc)
  list(GET f 2 type)
  list(GET f 3 san)
  set(build "${WORK}/${name}")
  set(log "${WORK}/logs/${name}.log")
  set(config_args -S "${ROOT}" -B "${build}" "-DCMAKE_C_COMPILER=${cc}" "-DCMAKE_BUILD_TYPE=${type}")
  if(NOT san STREQUAL "")
    set(flags "-O1 -g -fsanitize=${san} -fno-omit-frame-pointer -fno-sanitize-recover=all")
    list(APPEND config_args "-DCMAKE_C_FLAGS=${flags}" "-DCMAKE_EXE_LINKER_FLAGS=-fsanitize=${san}")
  endif()
  message(STATUS "arm ${name}")
  if(NOT san STREQUAL "")
    # A toolchain without this sanitizer runtime is BLOCKED, never PASS.
    file(WRITE "${WORK}/probe/probe.c" "int main(void){return 0;}\n")
    execute_process(COMMAND ${cc} -fsanitize=${san} "${WORK}/probe/probe.c" -o "${WORK}/probe/${name}"
      RESULT_VARIABLE probe_rc OUTPUT_VARIABLE probe_out ERROR_VARIABLE probe_out)
    if(probe_rc EQUAL 0)
      execute_process(COMMAND "${WORK}/probe/${name}" RESULT_VARIABLE probe_rc
        OUTPUT_VARIABLE probe_out ERROR_VARIABLE probe_out)
    endif()
    if(NOT probe_rc EQUAL 0)
      file(WRITE "${log}" "${probe_out}\n")
      list(APPEND blocked_arms "${name} (sanitizer runtime unavailable on this host)")
      continue()
    endif()
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} ${config_args}
    OUTPUT_VARIABLE o1 ERROR_VARIABLE o1 RESULT_VARIABLE configure_rc)
  set(o2 "")
  set(o3 "")
  set(build_rc "skipped")
  set(test_rc "skipped")
  if(configure_rc EQUAL 0)
    execute_process(COMMAND ${CMAKE_COMMAND} --build "${build}" --parallel 4
      OUTPUT_VARIABLE o2 ERROR_VARIABLE o2 RESULT_VARIABLE build_rc)
  endif()
  if(build_rc STREQUAL "0")
    execute_process(COMMAND ${CMAKE_CTEST_COMMAND} -V WORKING_DIRECTORY "${build}" TIMEOUT ${ARM_TIMEOUT}
      OUTPUT_VARIABLE o3 ERROR_VARIABLE o3 RESULT_VARIABLE test_rc)
  endif()
  file(WRITE "${log}" "${o1}\n${o2}\n${o3}\n")
  record_output(${name} "${o3}")
  set(passed 0)
  set(total 0)
  # CMake 4 omits the failure clause when every test passed.
  if(o3 MATCHES "tests passed, ([0-9]+) tests? failed out of ([0-9]+)")
    set(total ${CMAKE_MATCH_2})
    math(EXPR passed "${CMAKE_MATCH_2} - ${CMAKE_MATCH_1}")
  elseif(o3 MATCHES "100% tests passed out of ([0-9]+)")
    set(total ${CMAKE_MATCH_1})
    set(passed ${CMAKE_MATCH_1})
  endif()
  # What this host cannot show is named, and is not among those that passed.
  set(skipped "")
  string(REPLACE ";" "," flat "${o3}")
  string(REPLACE "\n" ";" flat "${flat}")
  foreach(line IN LISTS flat)
    if(line MATCHES "^[ \t]*[0-9]+ - ([a-z0-9_]+) \\(Skipped\\)")
      string(APPEND skipped "\"${CMAKE_MATCH_1}\", ")
      math(EXPR passed "${passed} - 1")
    endif()
  endforeach()
  string(REGEX REPLACE ", $" "" skipped "${skipped}")
  execute_process(COMMAND ${cc} --version OUTPUT_VARIABLE ccv)
  string(REGEX REPLACE "\n.*" "" ccv "${ccv}")
  json_string(ccv_json "${ccv}")
  if(test_rc STREQUAL "0" AND total GREATER 0)
    set(result "PASS")
  else()
    set(result "FAIL")
    set(overall "FAIL")
  endif()
  math(EXPR total_assertions "${total_assertions} + ${ARM_ASSERTIONS}")
  string(APPEND arm_json
    "    {\"name\": \"${name}\", \"result\": \"${result}\", \"compiler\": ${ccv_json},\n"
    "     \"configure_exit\": \"${configure_rc}\", \"build_exit\": \"${build_rc}\", \"test_exit\": \"${test_rc}\",\n"
    "     \"tests_passed\": ${passed}, \"tests_total\": ${total}, \"tests_skipped\": [${skipped}], \"assertions\": ${ARM_ASSERTIONS},\n"
    "     \"suites\": ${ARM_SUITES},\n"
    "     \"concurrency_arms\": ${ARM_CONCURRENCY},\n"
    "     \"resource_counters\": ${ARM_COUNTERS},\n"
    "     \"timing\": ${ARM_TIMING}},\n")
  string(APPEND summary "ARM=${name} RESULT=${result} TESTS=${passed}/${total} SKIPPED=[${skipped}] ASSERTIONS=${ARM_ASSERTIONS}\n")
  if(result STREQUAL "FAIL")
    # Bounded failure excerpt on the console; the full log is kept.
    set(excerpt "${o1}\n${o2}\n${o3}")
    string(LENGTH "${excerpt}" n)
    if(n GREATER 4000)
      math(EXPR from "${n} - 4000")
      string(SUBSTRING "${excerpt}" ${from} 4000 excerpt)
    endif()
    message("---- ${name} (tail) ----\n${excerpt}\n----")
    string(REPLACE ";" "' '" repro "${config_args}")
    string(APPEND summary "REPRODUCE=cmake '${repro}' && cmake --build '${build}' && ctest --test-dir '${build}' -V\n")
    # A few diagnostic lines travel with the summary.
    string(REPLACE ";" "," flat "${o1}\n${o2}\n${o3}")
    string(REPLACE "\n" ";" flat "${flat}")
    list(FILTER flat INCLUDE REGEX "error|Error|FAIL |runtime error|WARNING: |Failed")
    list(LENGTH flat n)
    if(n GREATER 8)
      list(SUBLIST flat 0 8 flat)
    endif()
    foreach(line IN LISTS flat)
      string(SUBSTRING "${line}" 0 240 line)
      string(APPEND summary "  ${name}: ${line}\n")
    endforeach()
  endif()
endforeach()

# --- valgrind memcheck over the plain release binaries (Linux) -------------
if(SKIP_VALGRIND)
  list(APPEND na_arms "valgrind (disabled for this platform)")
elseif(NOT CMAKE_HOST_APPLE)
  find_program(VALGRIND valgrind)
  if(VALGRIND AND EXISTS "${WORK}/gcc-release")
    file(GLOB binaries "${WORK}/gcc-release/test_*" "${WORK}/gcc-release/aios_qualification")
    set(result "PASS")
    set(count 0)
    set(failed "")
    set(failure_json "")
    set(failure_summary "")
    set(slowest 0)
    set(slowest_name "none")
    cmake_host_system_information(RESULT memory_mib QUERY AVAILABLE_PHYSICAL_MEMORY)
    foreach(bin IN LISTS binaries)
      if(IS_DIRECTORY "${bin}")
        continue()
      endif()
      get_filename_component(test_name "${bin}" NAME)
      # Timing is meaningless under instrumentation.
      if(test_name MATCHES "timing$" OR test_name MATCHES "\\.")
        continue()
      endif()
      # They start processes with limits of their own. Valgrind keeps RLIMIT_NOFILE to itself and
      # refuses to lower it, and without its limits a new process does not go on, as it should.
      if(test_name MATCHES "^test_(process|process_cycles|process_contained|elpis_transport|web_pages)$")
        list(APPEND na_arms "valgrind ${test_name} (Valgrind does not let a new process limit its descriptors)")
        continue()
      endif()
      math(EXPR count "${count} + 1")
      string(TIMESTAMP began "%s" UTC)
      # Fair scheduling: the default lets spinning threads starve the others.
      execute_process(COMMAND ${VALGRIND} --fair-sched=yes --error-exitcode=99 --leak-check=full
          --errors-for-leak-kinds=definite,indirect,possible "${bin}"
        TIMEOUT ${VALGRIND_TIMEOUT}
        OUTPUT_VARIABLE o ERROR_VARIABLE o RESULT_VARIABLE rc)
      string(TIMESTAMP ended "%s" UTC)
      math(EXPR seconds "${ended} - ${began}")
      if(seconds GREATER slowest)
        set(slowest ${seconds})
        set(slowest_name "${test_name}")
      endif()
      file(WRITE "${WORK}/logs/valgrind-${test_name}.log" "${o}")
      if(NOT rc STREQUAL "0")
        set(result "FAIL")
        set(overall "FAIL")
        string(APPEND failed " ${test_name}")
        # Which kind it is, and the first words of it, bounded; the whole log is kept.
        describe_failure(class lines "${rc}" ${seconds} ${VALGRIND_TIMEOUT} "${o}")
        string(APPEND failure_summary "  ${test_name}: ${class}, exit '${rc}', ${seconds} s of ${VALGRIND_TIMEOUT}\n")
        set(line_json "")
        foreach(line IN LISTS lines)
          string(REGEX REPLACE "[\r\t]" " " line "${line}")
          json_string(l "${line}")
          string(APPEND line_json "${l}, ")
          string(APPEND failure_summary "    ${line}\n")
        endforeach()
        string(REGEX REPLACE ", $" "" line_json "${line_json}")
        json_string(rc_json "${rc}")
        string(APPEND failure_json "{\"binary\": \"${test_name}\", \"class\": \"${class}\", \"exit\": ${rc_json}, \"seconds\": ${seconds}, \"first_lines\": [${line_json}]}, ")
      endif()
    endforeach()
    if(count EQUAL 0)
      set(result "FAIL")
      set(overall "FAIL")
    endif()
    string(REGEX REPLACE ", $" "" failure_json "${failure_json}")
    string(APPEND arm_json "    {\"name\": \"valgrind-memcheck\", \"result\": \"${result}\", \"binaries\": ${count}, \"failed\": \"${failed}\",\n"
      "     \"limit_seconds\": ${VALGRIND_TIMEOUT}, \"slowest\": \"${slowest_name}\", \"slowest_seconds\": ${slowest}, \"available_mib_before\": ${memory_mib}, \"failures\": [${failure_json}]},\n")
    string(APPEND summary "ARM=valgrind-memcheck RESULT=${result} BINARIES=${count}${failed} SLOWEST=${slowest_name}:${slowest}s LIMIT=${VALGRIND_TIMEOUT}s\n${failure_summary}")
  else()
    list(APPEND blocked_arms "valgrind (not found)")
  endif()
endif()
foreach(b IN LISTS blocked_arms)
  json_string(b_json "${b}")
  string(APPEND arm_json "    {\"name\": ${b_json}, \"result\": \"BLOCKED\"},\n")
  string(APPEND summary "ARM=${b} RESULT=BLOCKED\n")
endforeach()
foreach(b IN LISTS na_arms)
  json_string(b_json "${b}")
  string(APPEND arm_json "    {\"name\": ${b_json}, \"result\": \"NOT_APPLICABLE\"},\n")
endforeach()
string(REGEX REPLACE ",\n$" "\n" arm_json "${arm_json}")
# A blocked arm is never a PASS.
list(LENGTH blocked_arms blocked_count)
if(overall STREQUAL "PASS" AND blocked_count GREATER 0)
  set(overall "PARTIAL")
endif()

json_string(platform_json "${platform}")
# macOS is not run by CI. On any other host its state for this source is open.
if(CMAKE_HOST_APPLE)
  set(darwin "${overall}")
else()
  set(darwin "DEFERRED_LOCAL_HOST")
endif()
file(WRITE "${OUT}"
"{
  \"phase\": \"${PHASE}\",
  \"status\": \"${overall}\",
  \"source_head\": \"${head}\",
  \"source_tree_clean\": ${tree_clean},
  \"source_manifest_sha256\": \"${manifest_digest}\",
  \"buildable_manifest_sha256\": \"${buildable_digest}\",
  \"platform\": ${platform_json},
  \"darwin_qualification\": \"${darwin}\",
  \"production_qualified\": false,
  \"canonical_promoted\": false,
  \"historical_source_parity\": \"BLOCKED\",
  \"external_application_integrated\": false,
  \"assertions_total_all_arms\": ${total_assertions},
  \"arms\": [
${arm_json}  ],
  \"source_sha256\": {
${hash_json}  }
}
")
# A receipt that does not parse is a failed run.
file(READ "${OUT}" written)
string(JSON parsed ERROR_VARIABLE json_error GET "${written}" phase)
if(json_error)
  message(FATAL_ERROR "receipt is not valid JSON: ${json_error}")
endif()
set(header "PHASE=${PHASE}\nSTATUS=${overall}\nSOURCE_HEAD=${head}\nTREE_CLEAN=${tree_clean}\nSOURCE_SHA256=${manifest_digest}\nBUILDABLE_SHA256=${buildable_digest}\nPLATFORM=${platform}\nDARWIN_QUALIFICATION=${darwin}\n")
file(WRITE "${WORK}/logs/summary.txt" "${header}${summary}")
message("${header}${summary}RECEIPT=${OUT}")
if(DEFINED ENV{GITHUB_ACTIONS})
  # One annotation carries the whole summary (newlines are %0A-encoded).
  set(note "${header}${summary}")
  string(REPLACE "%" "%25" note "${note}")
  string(REPLACE "\n" "%0A" note "${note}")
  execute_process(COMMAND ${CMAKE_COMMAND} -E echo "::notice title=AIOS qualification::${note}")
endif()
if(overall STREQUAL "FAIL")
  message(FATAL_ERROR "qualification failed")
endif()
