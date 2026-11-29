add_executable(rmdb_client main.cpp)
target_link_libraries(rmdb_client Threads::Threads ${READLINE_LIBRARY})
