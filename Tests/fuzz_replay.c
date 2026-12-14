/* Replays a libFuzzer target without libFuzzer (Apple's clang and gcc have none): random inputs, or the files named on
 * the command line. Link it with a fuzz_*.c file. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(int argc, char** argv) {
    if (argc > 1) {
        for (int i = 1; i < argc; i++) {
            FILE* f = fopen(argv[i], "rb");
            if (!f) { perror(argv[i]); return 1; }
            static uint8_t buf[1 << 16];
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            LLVMFuzzerTestOneInput(buf, n);
        }
        return 0;
    }
    unsigned long runs = 100000;
    srand(12345);
    static uint8_t buf[2048];
    for (unsigned long r = 0; r < runs; r++) {
        size_t n = (size_t)(rand() % sizeof(buf));
        int mode = rand() % 4;
        for (size_t i = 0; i < n; i++)
            buf[i] = mode == 0 ? (uint8_t)rand() : mode == 1 ? (uint8_t)(rand() % 3 ? 0 : rand()) : mode == 2 ? (uint8_t)(rand() & 1 ? 0xFF : 0) : (uint8_t)(rand() % 16);
        LLVMFuzzerTestOneInput(buf, n);
    }
    printf("fuzz replay: %lu inputs\n", runs);
    return 0;
}
