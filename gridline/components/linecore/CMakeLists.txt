# The line core: no hardware here, so the host tests (test/run_host_tests.py) build the same sources.
idf_component_register(SRCS "aec.c" "dtmf.c" "fsk.c" "hayes.c" "hook.c" "line.c" "modem.c" "ring.c" "tonegen.c" "v22.c" "vlink.c"
                       INCLUDE_DIRS "include")
