file(MAKE_DIRECTORY "${ROOT}/src")
set(project "${ROOT}/tiered.zrp")
file(WRITE "${project}" [=[{"name":"tiered","source":"src","binary":"bin","entry":"main"}]=])
file(WRITE "${ROOT}/src/main.zr" [=[
fn accumulate(n: int, x: int): int {
    var a = x;
    var j = 0;
    while (j < n) { a = a + j; j = j + 1; }
    return a;
}
var sum = 0;
var i = 0;
while (i < 400000) {
    sum = accumulate(12, sum);
    i = i + 1;
}
return sum;
]=])
execute_process(COMMAND "${CLI}" --compile "${project}" COMMAND_ERROR_IS_FATAL ANY)
foreach(source interp binary)
    foreach(mode off quick tiered)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E env ZR_VM_NO_CACHE=1 "${CLI}" "${project}"
            --execution-mode "${source}" --jit "${mode}" --jit-stats
            RESULT_VARIABLE status OUTPUT_VARIABLE result ERROR_VARIABLE stats OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 90)
        message(STATUS "${source} ${mode} ${result} ${stats}")
        if(NOT status EQUAL 0 OR NOT result STREQUAL "26400000")
            message(FATAL_ERROR "unexpected execution result")
        endif()
        if(mode STREQUAL off)
            if(NOT stats MATCHES "mode=off tier0_calls=0 tier1_calls=0")
                message(FATAL_ERROR "off mode executed native code")
            endif()
        elseif(NOT stats MATCHES "tier0_calls=[1-9]" OR NOT stats MATCHES "backedges=[1-9]")
            message(FATAL_ERROR "no profiled native loop")
        elseif(mode STREQUAL tiered AND NOT stats MATCHES "tier1_calls=[1-9]")
            message(FATAL_ERROR "no optimized calls")
        elseif(mode STREQUAL quick AND NOT stats MATCHES "tier1_calls=0")
            message(FATAL_ERROR "unexpected optimization")
        endif()
    endforeach()
endforeach()

foreach(invalid "bogus" "--jit")
    execute_process(COMMAND "${CLI}" "${project}" --jit "${invalid}" RESULT_VARIABLE status ERROR_VARIABLE err)
    if(status EQUAL 0 OR NOT err MATCHES "--jit")
        message(FATAL_ERROR "invalid JIT mode was not diagnosed")
    endif()
endforeach()

# Complete the first operation and fault at the second. The caller must see
# exactly one exception and a single catch effect in either native tier.
file(WRITE "${ROOT}/src/main.zr" [=[
fn checked(a: int, b: int): int {
    var x = a + b;
    return x * b;
}
var sum = 0;
var i = 0;
while (i < 800000) { sum = checked(sum, 1); i = i + 1; }
try { sum = checked(9223372036854775804, 2); }
catch (error) { sum = sum + 7; }
return sum;
]=])
foreach(mode off quick tiered)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env ZR_VM_NO_CACHE=1 "${CLI}" run "${project}"
        --jit "${mode}" --jit-stats RESULT_VARIABLE status OUTPUT_VARIABLE result
        ERROR_VARIABLE stats OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 90)
    message(STATUS "overflow ${mode} ${result} ${stats}")
    if(NOT status EQUAL 0 OR NOT result STREQUAL "800007")
        message(FATAL_ERROR "incorrect recovery or duplicated catch effect")
    endif()
    if(NOT mode STREQUAL off AND NOT stats MATCHES "guard_exits=[1-9]")
        message(FATAL_ERROR "expected checked native overflow recovery")
    endif()
endforeach()
