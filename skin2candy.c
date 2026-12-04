#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <zlib.h>

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#endif

static uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

static uint8_t paeth_predictor(int a, int b, int c) {
    int p = a + b - c;
    int pa = abs(p - a);
    int pb = abs(p - b);
    int pc = abs(p - c);
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    if (pb <= pc) return (uint8_t)b;
    return (uint8_t)c;
}

static uint8_t *decode_png_mem(const uint8_t *png, size_t len, int *out_w, int *out_h) {
    if (len < 33 || memcmp(png, "\x89PNG\r\n\x1a\n", 8) != 0) return NULL;

    size_t pos = 8;
    uint32_t w = 0, h = 0;
    uint8_t bit_depth = 0, color_type = 0;
    uint8_t *idat = NULL;
    size_t idat_len = 0;
    uint8_t palette[256][3];
    uint8_t trns[256];
    int has_plte = 0, has_trns = 0;
    int palette_entries = 0;

    memset(palette, 0, sizeof(palette));
    memset(trns, 255, sizeof(trns));

    while (pos + 12 <= len) {
        uint32_t clen = read_be32(png + pos);
        const uint8_t *ctype = png + pos + 4;
        const uint8_t *cdata = png + pos + 8;

        if (pos + 12 + (size_t)clen > len) break;

        if (memcmp(ctype, "IHDR", 4) == 0 && clen >= 13) {
            w = read_be32(cdata);
            h = read_be32(cdata + 4);
            bit_depth = cdata[8];
            color_type = cdata[9];
        } else if (memcmp(ctype, "PLTE", 4) == 0) {
            palette_entries = (int)(clen / 3);
            if (palette_entries > 256) palette_entries = 256;
            for (int i = 0; i < palette_entries; i++) {
                palette[i][0] = cdata[i * 3 + 0];
                palette[i][1] = cdata[i * 3 + 1];
                palette[i][2] = cdata[i * 3 + 2];
            }
            has_plte = 1;
        } else if (memcmp(ctype, "tRNS", 4) == 0) {
            int entries = (int)clen;
            if (entries > 256) entries = 256;
            memcpy(trns, cdata, (size_t)entries);
            has_trns = 1;
        } else if (memcmp(ctype, "IDAT", 4) == 0) {
            uint8_t *tmp = (uint8_t *)realloc(idat, idat_len + clen);
            if (!tmp) {
                free(idat);
                return NULL;
            }
            idat = tmp;
            memcpy(idat + idat_len, cdata, clen);
            idat_len += clen;
        } else if (memcmp(ctype, "IEND", 4) == 0) {
            break;
        }

        pos += 12 + (size_t)clen;
    }

    if (!idat || w == 0 || h == 0 || bit_depth != 8) {
        free(idat);
        return NULL;
    }

    int channels = 0;
    if (color_type == 0) channels = 1;
    else if (color_type == 2) channels = 3;
    else if (color_type == 3 && has_plte) channels = 1;
    else if (color_type == 4) channels = 2;
    else if (color_type == 6) channels = 4;
    else {
        free(idat);
        return NULL;
    }

    size_t stride = (size_t)w * (size_t)channels;
    size_t raw_size = (stride + 1) * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) {
        free(idat);
        return NULL;
    }

    uLongf dest_len = (uLongf)raw_size;
    if (uncompress(raw, &dest_len, idat, (uLong)idat_len) != Z_OK) {
        free(raw);
        free(idat);
        return NULL;
    }
    free(idat);

    uint8_t *recon = (uint8_t *)calloc((size_t)h * stride, 1);
    if (!recon) {
        free(raw);
        return NULL;
    }

    for (uint32_t y = 0; y < h; y++) {
        uint8_t ftype = raw[y * (stride + 1)];
        const uint8_t *src = raw + y * (stride + 1) + 1;
        uint8_t *dst = recon + y * stride;
        const uint8_t *prev = (y > 0) ? (recon + (y - 1) * stride) : NULL;

        for (size_t x = 0; x < stride; x++) {
            int a = (x >= (size_t)channels) ? dst[x - channels] : 0;
            int b = prev ? prev[x] : 0;
            int c = (prev && x >= (size_t)channels) ? prev[x - channels] : 0;
            uint8_t val = src[x];

            if (ftype == 1) val = (uint8_t)(val + a);
            else if (ftype == 2) val = (uint8_t)(val + b);
            else if (ftype == 3) val = (uint8_t)(val + ((a + b) >> 1));
            else if (ftype == 4) val = (uint8_t)(val + paeth_predictor(a, b, c));

            dst[x] = val;
        }
    }

    free(raw);

    uint8_t *rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!rgba) {
        free(recon);
        return NULL;
    }

    for (uint32_t i = 0; i < w * h; i++) {
        const uint8_t *p = recon + (size_t)i * (size_t)channels;

        if (color_type == 6) {
            memcpy(rgba + i * 4, p, 4);
        } else if (color_type == 2) {
            rgba[i * 4 + 0] = p[0];
            rgba[i * 4 + 1] = p[1];
            rgba[i * 4 + 2] = p[2];
            rgba[i * 4 + 3] = 255;
        } else if (color_type == 3) {
            uint8_t idx = p[0];
            if (idx < palette_entries) {
                rgba[i * 4 + 0] = palette[idx][0];
                rgba[i * 4 + 1] = palette[idx][1];
                rgba[i * 4 + 2] = palette[idx][2];
                rgba[i * 4 + 3] = has_trns ? trns[idx] : 255;
            } else {
                rgba[i * 4 + 0] = 0;
                rgba[i * 4 + 1] = 0;
                rgba[i * 4 + 2] = 0;
                rgba[i * 4 + 3] = 0;
            }
        } else if (color_type == 4) {
            rgba[i * 4 + 0] = p[0];
            rgba[i * 4 + 1] = p[0];
            rgba[i * 4 + 2] = p[0];
            rgba[i * 4 + 3] = p[1];
        } else {
            rgba[i * 4 + 0] = p[0];
            rgba[i * 4 + 1] = p[0];
            rgba[i * 4 + 2] = p[0];
            rgba[i * 4 + 3] = 255;
        }
    }

    free(recon);
    *out_w = (int)w;
    *out_h = (int)h;
    return rgba;
}

static uint8_t *encode_png_mem(const uint8_t *rgba, int w, int h, size_t *out_len) {
    size_t stride = (size_t)w * 4;
    size_t raw_size = (stride + 1) * (size_t)h;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) return NULL;

    for (int y = 0; y < h; y++) {
        raw[y * (stride + 1)] = 0;
        memcpy(raw + y * (stride + 1) + 1, rgba + (size_t)y * stride, stride);
    }

    uLongf comp_bound = compressBound((uLong)raw_size);
    uint8_t *comp = (uint8_t *)malloc((size_t)comp_bound);
    if (!comp) {
        free(raw);
        return NULL;
    }

    if (compress2(comp, &comp_bound, raw, (uLong)raw_size, Z_BEST_COMPRESSION) != Z_OK) {
        free(comp);
        free(raw);
        return NULL;
    }
    free(raw);

    size_t total = 8 + 25 + (12 + (size_t)comp_bound) + 12;
    uint8_t *png = (uint8_t *)malloc(total);
    if (!png) {
        free(comp);
        return NULL;
    }

    size_t p = 0;
    memcpy(png + p, "\x89PNG\r\n\x1a\n", 8);
    p += 8;

    write_be32(png + p, 13);
    memcpy(png + p + 4, "IHDR", 4);
    write_be32(png + p + 8, (uint32_t)w);
    write_be32(png + p + 12, (uint32_t)h);
    png[p + 16] = 8;
    png[p + 17] = 6;
    png[p + 18] = 0;
    png[p + 19] = 0;
    png[p + 20] = 0;

    uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
    crc = (uint32_t)crc32(crc, png + p + 4, 17);
    write_be32(png + p + 21, crc);
    p += 25;

    write_be32(png + p, (uint32_t)comp_bound);
    memcpy(png + p + 4, "IDAT", 4);
    memcpy(png + p + 8, comp, (size_t)comp_bound);

    crc = (uint32_t)crc32(0L, Z_NULL, 0);
    crc = (uint32_t)crc32(crc, png + p + 4, 4 + (uInt)comp_bound);
    write_be32(png + p + 8 + (size_t)comp_bound, crc);
    p += 12 + (size_t)comp_bound;
    free(comp);

    write_be32(png + p, 0);
    memcpy(png + p + 4, "IEND", 4);
    crc = (uint32_t)crc32(0L, Z_NULL, 0);
    crc = (uint32_t)crc32(crc, png + p + 4, 4);
    write_be32(png + p + 8, crc);
    p += 12;

    *out_len = p;
    return png;
}

static int open_file_dialog(char *out, size_t size) {
#ifdef _WIN32
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    out[0] = '\0';
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = "PNG Files\0*.png\0All Files\0*.*\0";
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)size;
    ofn.lpstrTitle = "Choose Minecraft Skin PNG";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    return GetOpenFileNameA(&ofn);
#else
    FILE *fp = popen(
        "zenity --file-selection --title='Choose Minecraft Skin PNG' "
        "--file-filter='PNG files | *.png' 2>/dev/null || "
        "kdialog --getopenfilename . '*.png' 2>/dev/null",
        "r");

    if (fp) {
        if (fgets(out, (int)size, fp)) {
            out[strcspn(out, "\r\n")] = '\0';
            if (pclose(fp) == 0 && out[0] != '\0') return 1;
        } else {
            pclose(fp);
        }
    }

    printf("Input skin PNG path: ");
    if (!fgets(out, (int)size, stdin)) return 0;
    out[strcspn(out, "\r\n")] = '\0';
    return out[0] != '\0';
#endif
}

static int save_file_dialog(char *out, size_t size) {
#ifdef _WIN32
    OPENFILENAMEA ofn;
    ZeroMemory(&ofn, sizeof(ofn));
    snprintf(out, size, "skin_ai_candy.png");
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = "PNG Files\0*.png\0All Files\0*.*\0";
    ofn.lpstrFile = out;
    ofn.nMaxFile = (DWORD)size;
    ofn.lpstrDefExt = "png";
    ofn.lpstrTitle = "Save AI Candy Skin PNG";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    return GetSaveFileNameA(&ofn);
#else
    FILE *fp = popen(
        "zenity --file-selection --save --confirm-overwrite "
        "--filename='skin_ai_candy.png' "
        "--title='Save AI Candy Skin PNG' "
        "--file-filter='PNG files | *.png' 2>/dev/null || "
        "kdialog --getsavefilename ./skin_ai_candy.png '*.png' 2>/dev/null",
        "r");

    if (fp) {
        if (fgets(out, (int)size, fp)) {
            out[strcspn(out, "\r\n")] = '\0';
            if (pclose(fp) == 0 && out[0] != '\0') return 1;
        } else {
            pclose(fp);
        }
    }

    printf("Output skin PNG path: ");
    if (!fgets(out, (int)size, stdin)) return 0;
    out[strcspn(out, "\r\n")] = '\0';
    return out[0] != '\0';
#endif
}

static uint8_t *read_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return NULL;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static int write_entire_file(const char *path, const uint8_t *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int ok = (fwrite(data, 1, len, f) == len);
    fclose(f);
    return ok;
}

static int clampi(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void candy_filter(uint8_t *rgba, int w, int h) {
    static const int pal[8][3] = {
        {255, 182, 193},
        {152, 251, 152},
        {255, 250, 205},
        {230, 230, 250},
        {210, 105,  30},
        {255, 105, 180},
        {173, 216, 230},
        {255, 228, 196}
    };

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *px = rgba + ((size_t)y * (size_t)w + (size_t)x) * 4;
            if (px[3] == 0) continue;

            int r = px[0];
            int g = px[1];
            int b = px[2];

            int best = 0;
            int bestd = 1 << 30;

            for (int i = 0; i < 8; i++) {
                int dr = r - pal[i][0];
                int dg = g - pal[i][1];
                int db = b - pal[i][2];
                int d = dr * dr + dg * dg + db * db;
                if (d < bestd) {
                    bestd = d;
                    best = i;
                }
            }

            int nr = (r * 3 + pal[best][0] * 2) / 5;
            int ng = (g * 3 + pal[best][1] * 2) / 5;
            int nb = (b * 3 + pal[best][2] * 2) / 5;

            nr = clampi(nr + 25, 0, 255);
            ng = clampi(ng + 15, 0, 255);
            nb = clampi(nb + 20, 0, 255);

            px[0] = (uint8_t)nr;
            px[1] = (uint8_t)ng;
            px[2] = (uint8_t)nb;
        }
    }
}

int main(int argc, char **argv) {
    char in_path[1024];
    char out_path[1024];

    if (argc > 1) {
        snprintf(in_path, sizeof(in_path), "%s", argv[1]);
    } else if (!open_file_dialog(in_path, sizeof(in_path))) {
        return 1;
    }

    size_t in_file_len = 0;
    uint8_t *in_file_bytes = read_entire_file(in_path, &in_file_len);
    if (!in_file_bytes) {
        fprintf(stderr, "Failed to read file: %s\n", in_path);
        return 1;
    }

    int w = 0, h = 0;
    uint8_t *rgba = decode_png_mem(in_file_bytes, in_file_len, &w, &h);
    free(in_file_bytes);

    if (!rgba) {
        fprintf(stderr, "Failed to decode PNG: %s\n", in_path);
        return 1;
    }

    candy_filter(rgba, w, h);

    if (argc > 2) {
        snprintf(out_path, sizeof(out_path), "%s", argv[2]);
    } else if (!save_file_dialog(out_path, sizeof(out_path))) {
        free(rgba);
        return 1;
    }

    size_t out_png_len = 0;
    uint8_t *out_png = encode_png_mem(rgba, w, h, &out_png_len);
    free(rgba);

    if (!out_png) {
        fprintf(stderr, "Failed to encode PNG.\n");
        return 1;
    }

    if (!write_entire_file(out_path, out_png, out_png_len)) {
        fprintf(stderr, "Failed to write PNG: %s\n", out_path);
        free(out_png);
        return 1;
    }

    free(out_png);
    return 0;
}
