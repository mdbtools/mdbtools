mdb-schema "$patched/index-num.accdb" postgres 2>&1 | sed -n '/^ERROR/p;/^mdb_/p;/_pkey/p'
