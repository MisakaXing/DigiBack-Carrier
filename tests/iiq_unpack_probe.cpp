// Independent file-format check: LibRaw open/unpack only, before dcraw_process.
// Compile with pkg-config --cflags --libs libraw; output is full sensor u16le.
#include <libraw/libraw.h>
#include <cstdio>
#include <vector>

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    LibRaw raw;
    int rc = raw.open_file(argv[1]);
    if (rc == LIBRAW_SUCCESS) rc = raw.unpack();
    if (rc != LIBRAW_SUCCESS) {
        std::fprintf(stderr, "%s\n", libraw_strerror(rc));
        return 2;
    }
    const auto &d = raw.imgdata;
    if (!d.rawdata.raw_image || !d.sizes.raw_width || !d.sizes.raw_height) return 3;
    FILE *out = std::fopen(argv[2], "wbx");
    if (!out) { std::perror("new sensor output"); return 4; }
    const unsigned pitch = d.sizes.raw_pitch ? d.sizes.raw_pitch : d.sizes.raw_width * 2;
    if (pitch < d.sizes.raw_width * 2) { std::fclose(out); return 5; }
    std::vector<unsigned char> row(d.sizes.raw_width * 2);
    for (unsigned y = 0; y < d.sizes.raw_height; ++y) {
        const auto *p = reinterpret_cast<const unsigned short *>(
            reinterpret_cast<const unsigned char *>(d.rawdata.raw_image) + y * pitch);
        for (unsigned x = 0; x < d.sizes.raw_width; ++x) {
            row[x * 2] = p[x] & 255;
            row[x * 2 + 1] = p[x] >> 8;
        }
        if (std::fwrite(row.data(), 1, row.size(), out) != row.size()) { std::fclose(out); return 6; }
    }
    if (std::fclose(out)) return 7;
    std::printf("{\"decoder\":\"LibRaw %s open/unpack only\",\"raw_width\":%u,\"raw_height\":%u,"
                "\"active_width\":%u,\"active_height\":%u,\"left\":%u,\"top\":%u,"
                "\"iso\":%.9g,\"wb\":[%.9g,%.9g,%.9g]}\n",
                LibRaw::version(), d.sizes.raw_width, d.sizes.raw_height, d.sizes.width, d.sizes.height,
                d.sizes.left_margin, d.sizes.top_margin, d.other.iso_speed,
                d.color.cam_mul[0], d.color.cam_mul[1], d.color.cam_mul[2]);
    return 0;
}
