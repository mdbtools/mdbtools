mdb-import "$patched/import.mdb" Products tests/cli/import-values.csv >/dev/null && ./src/util/mdb-export "$patched/import.mdb" Products | tail -n 2
