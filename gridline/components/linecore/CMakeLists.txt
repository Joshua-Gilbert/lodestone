# The line core: no hardware here, so the host tests (test/run_host_tests.py) build the same sources.
idf_component_register(SRCS "dtmf.c" "hook.c" "line.c" "ring.c" "tonegen.c"
                       INCLUDE_DIRS "include")
