find_package(PkgConfig REQUIRED)
pkg_check_modules(PQ REQUIRED IMPORTED_TARGET libpq)

create_radapter_plugin(radapter_pq
    FILES pq.cpp pg_async.cpp
)

target_link_libraries(radapter_pq PRIVATE PkgConfig::PQ)
