/* Regression test for examples/gznorm.c.
 * Build from the zlib directory, after libz.a exists:
 *   gcc -O2 -ftrivial-auto-var-init=zero -I. -o gznormtest test/gznormtest.c libz.a
 *   ./gznormtest
 * The auto-init flag matters: without it, some compilers reuse the stack slot
 * of gznorm's per-chunk locals and the old bug still appears to work.
 */
#define GZNORM_TEST
#include "../examples/gznorm.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned xorshift(unsigned *state) {
    unsigned x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

/* Write one gzip member. Returns 0 on success. */
static int gzip_member(FILE *out, const unsigned char *data, size_t n,
                       int level) {
    z_stream strm;
    unsigned char buf[16384];
    int ret;

    memset(&strm, 0, sizeof(strm));
    ret = deflateInit2(&strm, level, Z_DEFLATED, 15 + 16, 8,
                       Z_DEFAULT_STRATEGY);
    if (ret != Z_OK)
        return 1;
    strm.next_in = (Bytef *)data;
    strm.avail_in = (uInt)n;
    do {
        strm.next_out = buf;
        strm.avail_out = sizeof(buf);
        ret = deflate(&strm, Z_FINISH);
        if (fwrite(buf, 1, sizeof(buf) - strm.avail_out, out) !=
                sizeof(buf) - strm.avail_out) {
            deflateEnd(&strm);
            return 1;
        }
    } while (ret == Z_OK);
    deflateEnd(&strm);
    return ret == Z_STREAM_END ? 0 : 1;
}

/* Inflate a gzip stream into *out (malloc'd). Returns 0 on success. */
static int gunzip_all(const unsigned char *in, size_t n,
                      unsigned char **out, size_t *outn) {
    z_stream strm;
    size_t cap = n + 64, got = 0;
    unsigned char *buf = malloc(cap ? cap : 1);
    int ret;
    size_t left = n;

    if (buf == NULL)
        return 1;
    memset(&strm, 0, sizeof(strm));
    if (inflateInit2(&strm, 15 + 16) != Z_OK) {
        free(buf);
        return 1;
    }
    strm.avail_in = 0;
    ret = Z_OK;
    while (ret != Z_STREAM_END) {
        if (strm.avail_in == 0) {
            if (left == 0) {
                inflateEnd(&strm);
                free(buf);
                return 1;
            }
            strm.next_in = (Bytef *)in + (n - left);
            strm.avail_in = left > (size_t)(1u << 20) ? (1u << 20) : (uInt)left;
            left -= strm.avail_in;
        }
        if (got + 65536 > cap) {
            unsigned char *grown;
            cap = cap * 2 + 65536;
            grown = realloc(buf, cap);
            if (grown == NULL) {
                inflateEnd(&strm);
                free(buf);
                return 1;
            }
            buf = grown;
        }
        strm.next_out = buf + got;
        strm.avail_out = (uInt)(cap - got > 65536 ? 65536 : cap - got);
        ret = inflate(&strm, Z_NO_FLUSH);
        got = strm.total_out;
        if (ret != Z_OK && ret != Z_STREAM_END) {
            inflateEnd(&strm);
            free(buf);
            return 1;
        }
    }
    inflateEnd(&strm);
    *out = buf;
    *outn = got;
    return 0;
}

static int read_all(FILE *fp, unsigned char **out, size_t *outn) {
    size_t cap = 4096, n = 0;
    unsigned char *buf = malloc(cap);
    if (buf == NULL)
        return 1;
    for (;;) {
        size_t got;
        if (n == cap) {
            unsigned char *grown = realloc(buf, cap * 2);
            if (grown == NULL) {
                free(buf);
                return 1;
            }
            buf = grown;
            cap *= 2;
        }
        got = fread(buf + n, 1, cap - n, fp);
        n += got;
        if (got == 0)
            break;
    }
    if (ferror(fp)) {
        free(buf);
        return 1;
    }
    *out = buf;
    *outn = n;
    return 0;
}

/* Normalize gz[0..n) and check that it inflates back to plain[0..pn). */
static int expect_normalize(const char *name, const unsigned char *gz, size_t n,
                            const unsigned char *plain, size_t pn) {
    FILE *in = tmpfile();
    FILE *out = tmpfile();
    char *err = NULL;
    unsigned char *norm = NULL, *back = NULL;
    size_t nn = 0, bn = 0;
    unsigned long crc_got, crc_want, isize;
    int ret;

    if (in == NULL || out == NULL) {
        fprintf(stderr, "%s: tmpfile failed\n", name);
        return 1;
    }
    if (fwrite(gz, 1, n, in) != n) {
        fprintf(stderr, "%s: write input failed\n", name);
        fclose(in);
        fclose(out);
        return 1;
    }
    rewind(in);
    ret = gzip_normalize(in, out, &err);
    if (ret != 0) {
        fprintf(stderr, "%s: gznorm failed: %s\n", name,
                err != NULL ? err : "(no message)");
        free(err);
        fclose(in);
        fclose(out);
        return 1;
    }
    free(err);
    rewind(out);
    if (read_all(out, &norm, &nn) != 0 || nn < 18) {
        fprintf(stderr, "%s: short normalize output (%zu)\n", name, nn);
        free(norm);
        fclose(in);
        fclose(out);
        return 1;
    }
    if (gunzip_all(norm, nn, &back, &bn) != 0) {
        fprintf(stderr, "%s: normalized stream does not inflate\n", name);
        free(norm);
        fclose(in);
        fclose(out);
        return 1;
    }
    if (bn != pn || (pn != 0 && memcmp(back, plain, pn) != 0)) {
        fprintf(stderr, "%s: data mismatch (got %zu, want %zu)\n", name, bn, pn);
        free(norm);
        free(back);
        fclose(in);
        fclose(out);
        return 1;
    }
    crc_want = crc32_z(0L, plain, pn);
    crc_got = (unsigned long)norm[nn - 8] |
              ((unsigned long)norm[nn - 7] << 8) |
              ((unsigned long)norm[nn - 6] << 16) |
              ((unsigned long)norm[nn - 5] << 24);
    isize = (unsigned long)norm[nn - 4] |
            ((unsigned long)norm[nn - 3] << 8) |
            ((unsigned long)norm[nn - 2] << 16) |
            ((unsigned long)norm[nn - 1] << 24);
    if (crc_got != crc_want || isize != (unsigned long)(pn & 0xffffffffu)) {
        fprintf(stderr, "%s: trailer crc %08lx want %08lx, isize %lu want %lu\n",
                name, crc_got, crc_want, isize,
                (unsigned long)(pn & 0xffffffffu));
        free(norm);
        free(back);
        fclose(in);
        fclose(out);
        return 1;
    }

    /* A second pass must not change the normalized stream. */
    {
        FILE *in2 = tmpfile();
        FILE *out2 = tmpfile();
        unsigned char *norm2 = NULL;
        size_t n2 = 0;
        err = NULL;
        if (in2 == NULL || out2 == NULL ||
                fwrite(norm, 1, nn, in2) != nn) {
            fprintf(stderr, "%s: second pass setup failed\n", name);
            free(norm);
            free(back);
            fclose(in);
            fclose(out);
            if (in2) fclose(in2);
            if (out2) fclose(out2);
            return 1;
        }
        rewind(in2);
        ret = gzip_normalize(in2, out2, &err);
        if (ret != 0) {
            fprintf(stderr, "%s: second gznorm failed: %s\n", name,
                    err != NULL ? err : "(no message)");
            free(err);
            free(norm);
            free(back);
            fclose(in);
            fclose(out);
            fclose(in2);
            fclose(out2);
            return 1;
        }
        free(err);
        rewind(out2);
        if (read_all(out2, &norm2, &n2) != 0 || n2 != nn ||
                memcmp(norm2, norm, nn) != 0) {
            fprintf(stderr, "%s: second normalize changed the output\n", name);
            free(norm2);
            free(norm);
            free(back);
            fclose(in);
            fclose(out);
            fclose(in2);
            fclose(out2);
            return 1;
        }
        free(norm2);
        fclose(in2);
        fclose(out2);
    }

    free(norm);
    free(back);
    fclose(in);
    fclose(out);
    printf("  %s ok\n", name);
    return 0;
}

static int write_members(FILE *fp, const unsigned char *a, size_t an, int al,
                         const unsigned char *b, size_t bn, int bl) {
    if (an && gzip_member(fp, a, an, al) != 0)
        return 1;
    if (bn && gzip_member(fp, b, bn, bl) != 0)
        return 1;
    return 0;
}

int main(void) {
    int fails = 0;
    unsigned char *plain, *second, *both, *gz;
    size_t i, pn, sn, gz_n;
    unsigned seed = 0xC0FFEEu;
    FILE *fp;

    printf("gznorm chunk-boundary tests\n");

    /* Empty input becomes an empty gzip member. */
    fails += expect_normalize("empty", (const unsigned char *)"", 0,
                              (const unsigned char *)"", 0);

    /* Small member, fits in one chunk. */
    fp = tmpfile();
    if (fp == NULL)
        return 1;
    if (gzip_member(fp, (const unsigned char *)"Hello, gznorm.", 14, 9) != 0)
        return 1;
    rewind(fp);
    if (read_all(fp, &gz, &gz_n) != 0)
        return 1;
    fclose(fp);
    fails += expect_normalize("small", gz, gz_n,
                              (const unsigned char *)"Hello, gznorm.", 14);
    free(gz);

    /* Stored blocks, larger than CHUNK, so the block crosses a read. */
    pn = 20000;
    plain = malloc(pn);
    if (plain == NULL)
        return 1;
    for (i = 0; i < pn; i++)
        plain[i] = (unsigned char)(i & 0xff);
    fp = tmpfile();
    if (gzip_member(fp, plain, pn, Z_NO_COMPRESSION) != 0)
        return 1;
    rewind(fp);
    if (read_all(fp, &gz, &gz_n) != 0)
        return 1;
    fclose(fp);
    printf("  stored member compressed size %zu\n", gz_n);
    fails += expect_normalize("stored-cross-chunk", gz, gz_n, plain, pn);
    free(gz);

    /* Two members. The second is incompressible and crosses several chunks,
       so the combined CRC needs the full member length, not one chunk. */
    sn = 50000;
    second = malloc(sn);
    if (second == NULL)
        return 1;
    for (i = 0; i < sn; i++)
        second[i] = (unsigned char)xorshift(&seed);
    both = malloc(14 + sn);
    memcpy(both, "Hello, gznorm.", 14);
    memcpy(both + 14, second, sn);
    fp = tmpfile();
    if (write_members(fp, (const unsigned char *)"Hello, gznorm.", 14, 9,
                      second, sn, 1) != 0)
        return 1;
    rewind(fp);
    if (read_all(fp, &gz, &gz_n) != 0)
        return 1;
    fclose(fp);
    printf("  two-member compressed size %zu\n", gz_n);
    fails += expect_normalize("two-members", gz, gz_n, both, 14 + sn);
    free(gz);

    /* Find a member whose 8-byte trailer straddles a 16KB read. */
    {
        int found = 0;
        for (pn = 16000; pn < 20000 && !found; pn++) {
            unsigned char *payload = malloc(pn);
            size_t start;
            if (payload == NULL)
                return 1;
            memset(payload, 0x5a, pn);
            fp = tmpfile();
            if (gzip_member(fp, payload, pn, Z_NO_COMPRESSION) != 0)
                return 1;
            rewind(fp);
            if (read_all(fp, &gz, &gz_n) != 0)
                return 1;
            fclose(fp);
            start = gz_n - 8;
            if (gz_n > 16384 && start / 16384 != (gz_n - 1) / 16384) {
                printf("  trailer straddle at uncompressed %zu, gzip %zu\n",
                       pn, gz_n);
                fails += expect_normalize("trailer-straddle", gz, gz_n,
                                          payload, pn);
                found = 1;
            }
            free(gz);
            free(payload);
        }
        if (!found) {
            fprintf(stderr, "trailer-straddle: no size crossed the boundary\n");
            fails++;
        }
    }

    free(plain);
    free(second);
    free(both);
    if (fails) {
        fprintf(stderr, "%d gznorm test(s) failed\n", fails);
        return 1;
    }
    printf("gznorm tests passed\n");
    return 0;
}
