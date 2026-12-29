// main.c -- runs gridline's host tests: the line core (tones, DTMF, hook, ring, the call state machine) built for
// the host from components/linecore, the same sources the ESP32 builds.
#include "check.h"

int g_checks, g_fails;
const char *g_test = "";

int main(int argc, char **argv)
{
    struct { const char *name; void (*fn)(void); } suites[] = {
        {"tones", test_tones}, {"dtmf", test_dtmf}, {"hook", test_hook}, {"ring", test_ring}, {"line", test_line},
        {"modem", test_modem}, {"v22", test_v22}, {"voice", test_voice}, {"hayes", test_hayes}, {"cell", test_cell},
    };
    for (unsigned i = 0; i < sizeof suites / sizeof suites[0]; i++) {
        if (argc > 1 && strcmp(argv[1], suites[i].name)) continue;
        int f0 = g_fails, c0 = g_checks;
        suites[i].fn();
        printf("%-6s %4d checks, %d failed\n", suites[i].name, g_checks - c0, g_fails - f0);
    }
    printf("%s: %d checks, %d failed\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
