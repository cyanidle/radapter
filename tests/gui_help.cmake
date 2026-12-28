cmake_minimum_required(VERSION 3.16)

# --gui --help must print the help without loading the GUI plugin: the same
# command has to succeed where radapter_gui is not installed.
execute_process(
    COMMAND "${RADAPTER}" --gui --help
    RESULT_VARIABLE result
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    TIMEOUT 30)
if (NOT result STREQUAL "0")
    message(FATAL_ERROR "--gui --help: expected exit 0, got ${result}\n${err}")
endif()
string(FIND "${out}${err}" "--gui" found)
if (found EQUAL -1)
    message(FATAL_ERROR "--gui --help: no usage text in the output\n${out}\n${err}")
endif()
if (err MATCHES "unavailable")
    message(FATAL_ERROR "--gui --help tried to load the GUI plugin\n${err}")
endif()
