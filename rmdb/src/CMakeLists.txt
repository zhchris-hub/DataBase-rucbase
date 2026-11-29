include_directories(${CMAKE_CURRENT_SOURCE_DIR})

add_subdirectory(analyze)
add_subdirectory(record)
add_subdirectory(index)
add_subdirectory(system)
add_subdirectory(execution)
add_subdirectory(parser)
add_subdirectory(optimizer)
add_subdirectory(storage)
add_subdirectory(common)
add_subdirectory(replacer)
add_subdirectory(transaction)
add_subdirectory(recovery)



target_link_libraries(parser execution pthread)

add_executable(rmdb rmdb.cpp)
target_link_libraries(rmdb parser execution ${READLINE_LIBRARY} Threads::Threads planner analyze)

add_executable(unit_test unit_test.cpp)
target_link_libraries(unit_test storage lru_replacer record index system execution transaction recovery planner analyze gtest_main Threads::Threads)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/test_work/unit)
add_test(NAME unit_test COMMAND unit_test)
set_tests_properties(unit_test PROPERTIES WORKING_DIRECTORY ${CMAKE_BINARY_DIR}/test_work/unit TIMEOUT 180)
add_subdirectory(test)
