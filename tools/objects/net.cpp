// net MODEL SIZE THREADS : reads pictures of 3 x SIZE x SIZE floats from stdin and writes SIZE x SIZE floats for each.
#include "net.h"
#include <cstdlib>

int main(int argc, char **argv) {
    seg::Net net;
    if (argc < 4 || !net.load(argv[1])) return 1;
    const int size = atoi(argv[2]);
    net.threads = atoi(argv[3]);
    std::vector<float> in(3 * size * size), out(size * size);
    while (fread(in.data(), 4, in.size(), stdin) == in.size()) {
        seg::Tensor t;
        t.size(3, size, size);
        for (int c = 0; c < 3; c++)
            for (int i = 0; i < size * size; i++) t.d[i * 8 + c] = in[c * size * size + i];
        const seg::Tensor r = net.run(std::move(t));
        for (int i = 0; i < size * size; i++) out[i] = r.d[i * 8];
        fwrite(out.data(), 4, out.size(), stdout);
        fflush(stdout);
    }
}
