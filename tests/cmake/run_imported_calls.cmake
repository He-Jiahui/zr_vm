file(READ "${SOURCE_DIR}/test.zrp" manifest)
file(READ "${SOURCE_DIR}/lib.zr" lib)
file(READ "${SOURCE_DIR}/main.zr" main)
string(JSON manifest SET "${manifest}" typing "\"${TYPING}\"")

function(check_project name provider consumer expected)
    set(dir "${TEST_WORK_DIR}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/lib.zr" "${provider}")
    file(WRITE "${dir}/main.zr" "${consumer}")
    file(WRITE "${dir}/test.zrp" "${manifest}")
    if(EXECUTION_MODE STREQUAL "binary")
        execute_process(COMMAND "${CLI_EXE}" --compile "${dir}/test.zrp"
            RESULT_VARIABLE rc OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 40)
        if(NOT rc EQUAL 0 OR error MATCHES "error\\[" OR
           NOT EXISTS "${dir}/bin/main.zro" OR NOT EXISTS "${dir}/bin/lib.zro")
            message(FATAL_ERROR "${name} compile failed (${rc}) ${output}\n${error}")
        endif()
        # A binary request with available source can fall back to the interpreter.
        file(REMOVE "${dir}/main.zr" "${dir}/lib.zr")
    endif()
    execute_process(COMMAND "${CLI_EXE}" "${dir}/test.zrp" --execution-mode "${EXECUTION_MODE}" --emit-executed-via
        RESULT_VARIABLE rc OUTPUT_VARIABLE output ERROR_VARIABLE error TIMEOUT 40)
    string(REPLACE "\r\n" "\n" output "${output}")
    string(STRIP "${output}" output)
    set(expected "${expected}\ndone\nexecuted_via=${EXECUTION_MODE}")
    if(NOT rc EQUAL 0 OR error MATCHES "error\\[" OR NOT output STREQUAL expected)
        message(SEND_ERROR "${name} expected [${expected}], got (${rc}) [${output}]\n${error}")
    endif()
endfunction()

if(CASE STREQUAL "misdispatch")
    check_project(original "${lib}" "${main}" "f2")
    # Keep the capture and the caller adjacent, or insert the loop between them.
    set(loop "fn g() { for (var i = 0; i < 3; i += 1) { var x = i; } return 0; }\n")
    foreach(target 1 3 4 6)
        set(functions "")
        foreach(i RANGE ${target})
            string(APPEND functions "pub fn f${i}() { return \"f${i}\"; }\n")
        endforeach()
        set(caller "pub fn call() { return f${target}(); }\n")
        set(driver "let v = import(\"lib\"); println(v.call()); return \"done\";\n")
        check_project(after_${target} "${functions}${caller}${loop}" "${driver}" "f${target}")
        check_project(between_${target} "${functions}${loop}${caller}" "${driver}" "f${target}")
        check_project(first_${target} "${loop}${functions}${caller}" "${driver}" "f${target}")
    endforeach()
elseif(CASE STREQUAL "nested_function")
    check_project(captured "${lib}" "${main}" "2\n11")
    # An unused local function can collide with a different module slot too.
    set(provider [=[
fn first(): int { return 31; }
fn second(): int { return 7; }
fn target(): int { return 2; }
pub fn call(x: int, y: int): int {
    fn unused(): int { return 11; }
    return target();
}
]=])
    check_project(unused "${provider}" [=[let lib = import("lib"); println(lib.call(1, 2)); return "done";]=] "2")
elseif(CASE STREQUAL "literal")
    check_project(original "${lib}" "${main}" "sample\n0\nnull")
elseif(CASE STREQUAL "mutation")
    check_project(original "${lib}" "${main}" "6\nnull\n7\n10\n4\n6")
elseif(CASE STREQUAL "nullarg")
    if(TYPING STREQUAL "strict")
        string(REPLACE "f(a,b)" "f(a: object, b: object)" lib "${lib}")
    endif()
    check_project(original "${lib}" "${main}" "9\nnull")
    string(REPLACE "println(v.g());" "var n = null;\nprintln(v.g());" variable "${main}")
    string(REPLACE "v.f(null," "v.f(n," variable "${variable}")
    check_project(variable "${lib}" "${variable}" "9\nnull")
    foreach(value 1 true 1.5 null)
        string(REPLACE "\"\"" "${value}" driver "${main}")
        check_project(then_${value} "${lib}" "${driver}" "9\nnull")
    endforeach()
    set(triple [=[
pub fn g() { return "9"; }
pub fn f(a: object, b: object, c: object) {
    println(a);
    println(b);
    println(c);
    return 0;
}
]=])
    set(prefix "let v = import(\"lib\"); println(v.g());\n")
    check_project(first "${triple}" "${prefix}v.f(null, \"x\", 3); return \"done\";" "9\nnull\nx\n3")
    # One nested call leaves results in the later argument slots too.
    set(prefix [=[
let v = import("lib");
fn identity(x: string): string { return x; }
println(identity(v.g()));
]=])
    string(REPLACE "println(a)" "println(b)" pair "${lib}")
    check_project(second "${pair}" "${prefix}v.f(\"x\", null); return \"done\";" "9\nnull")
    check_project(middle "${triple}" "${prefix}v.f(1, null, \"x\"); return \"done\";" "9\n1\nnull\nx")
    check_project(last "${triple}" "${prefix}v.f(1, \"x\", null); return \"done\";" "9\n1\nx\nnull")
endif()
