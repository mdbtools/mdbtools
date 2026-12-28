mdb-schema --default-values -T "Products" test/data/nwind.mdb sqlite | sed -n '/^CREATE TABLE/,/^);/p'
