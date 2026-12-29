mdb-schema -T Shippers "$patched/index-count.mdb" postgres 2>&1 | sed -n '/^mdb_/p;/^CREATE TABLE/,/^);/p'
