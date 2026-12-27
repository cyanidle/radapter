find_package(PostgreSQL REQUIRED)

create_radapter_plugin(radapter_pq
    FILES pq.cpp pg_async.cpp
)

target_link_libraries(radapter_pq PRIVATE PostgreSQL::PostgreSQL)
