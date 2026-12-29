mdb-schema -T Shippers "$patched/index-entries.mdb" postgres 2>&1 | sed -n '/^mdb_/p;/^CREATE TABLE/,/^);/p'
