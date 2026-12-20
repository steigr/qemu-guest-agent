/*
 * Host test of the HP-UX agent's guest-request-part (hpux/core/dispatch.c): its checksums, on a
 * channel that loses bytes as HP-UX's /dev/tty0p1 does. The rest of the agent is tested in the guest
 * by its own --self-test (hpux/selftest.c), which has the same cases of the protocol but not this one:
 * a 20 KB file write in dompteur's parts of 512 bytes, one of which loses a run of bytes that leaves
 * valid base64 behind.
 *
 * Built from the agent's core, commands/protocol.c and commands/file.c (tests/Makefile); nothing of
 * HP-UX's own is needed.
 */
#include "core/base64.h"
#include "core/dispatch.h"
#include "core/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void qga_protocol_register(void);

static int checks = 0;
static int failures = 0;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

/* The reply to req, malloc'd. */
static char *reply(const char *req, size_t len)
{
    sbuf out;
    char *r;

    sb_init(&out);
    qga_handle(req, len, &out);
    r = qga_xstrdup(sb_cstr(&out));
    sb_free(&out);
    return r;
}

/* How the request went: its last reply, malloc'd, and the parts the agent refused. */
typedef struct {
    char *last;
    int refused;
} sent;

/* Sends line in parts of size bytes, as dompteur's internal/qga/parts.go does, with "crc32" when crc
 * is set. Part number lose_part loses lose_n characters of its base64 at lose_at on the way, the first
 * time it is sent; a part the agent refuses as broken (its checksum) is sent again, whole. */
static sent in_parts(const char *line, size_t size, int crc, int lose_part, size_t lose_at, size_t lose_n)
{
    size_t len = strlen(line), off = 0;
    int k = 0, lost = 0;
    sent s;

    s.last = NULL;
    s.refused = 0;
    while (off < len) {
        size_t n = len - off < size ? len - off : size;
        sbuf enc, req;
        char *got;

        sb_init(&enc);
        sb_init(&req);
        base64_encode((const unsigned char *)line + off, n, &enc);
        if (k == lose_part && !lost) {
            memmove(enc.p + lose_at, enc.p + lose_at + lose_n, enc.len - lose_at - lose_n);
            enc.len -= lose_n;
            lost = 1;
        }
        sb_puts(&req, "{\"execute\":\"guest-request-part\",\"arguments\":{");
        if (crc) {
            char sum[32];

            sprintf(sum, "\"crc32\":%lu,", qga_crc32((const unsigned char *)line + off, n));
            sb_puts(&req, sum);
        }
        sb_puts(&req, "\"data\":\"");
        sb_puts(&req, sb_cstr(&enc));
        sb_puts(&req, off == 0 ? "\",\"first\":true" : "\",\"first\":false");
        sb_puts(&req, off + n == len ? ",\"last\":true}}" : ",\"last\":false}}");
        CHECK(req.len <= 768 + 19);     /* dompteur's HPUXParts.Line, and "crc32":4294967295, */
        got = reply(req.p, req.len);
        sb_free(&enc);
        sb_free(&req);
        if (strstr(got, "\"desc\":\"" QGA_PART_CHECKSUM_ERR) != NULL && s.refused < 4) {
            s.refused++;
            free(got);
            continue;                   /* the same part again, whole */
        }
        if (off + n < len) {
            CHECK(strcmp(got, "{\"return\":{}}\n") == 0);
            free(got);
        } else {
            s.last = got;
        }
        off += n;
        k++;
    }
    return s;
}

/* A guest-file-write of the 20000 bytes at data to path, through in_parts; returns the bytes the
 * agent says it wrote, or -1. */
static long write_file(const char *path, const char *data, int crc, size_t lose_n, int *refused)
{
    sbuf enc;
    char *req, *at;
    sent s;
    long handle, count = -1;
    size_t b64, lose_at;

    sb_init(&enc);
    base64_encode((const unsigned char *)data, 20000, &enc);
    req = (char *)qga_xmalloc(enc.len + 512);
    sprintf(req, "{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"%s\",\"mode\":\"w\"}}", path);
    s = in_parts(req, 512, crc, -1, 0, 0);
    CHECK(s.last && strncmp(s.last, "{\"return\":", 10) == 0);
    handle = s.last ? atol(s.last + 10) : -1;
    free(s.last);

    sprintf(req, "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%ld,\"buf-b64\":\"%s\"}}",
            handle, sb_cstr(&enc));
    /* Part 3 loses lose_n characters of its base64, which is lose_n / 4 * 3 bytes of the request:
     * where they fall on a group of four of buf-b64's base64, it stays valid too, and the agent
     * would write lose_n / 4 * 3 / 4 * 3 bytes too few. */
    b64 = (size_t)(strstr(req, "\"buf-b64\":\"") - req) + 11;
    for (lose_at = 64; ((3 * 512 + lose_at / 4 * 3) - b64) % 4 != 0; lose_at += 4)
        ;
    s = in_parts(req, 512, crc, 3, lose_at, lose_n);
    *refused = s.refused;
    if (s.last && (at = strstr(s.last, "\"count\":")) != NULL)
        count = atol(at + 8);
    free(s.last);

    sprintf(req, "{\"execute\":\"guest-file-close\",\"arguments\":{\"handle\":%ld}}", handle);
    s = in_parts(req, 512, crc, -1, 0, 0);
    CHECK(s.last && strcmp(s.last, "{\"return\":{}}\n") == 0);
    free(s.last);
    free(req);
    sb_free(&enc);
    return count;
}

/* Whether path holds the 20000 bytes at data. */
static int file_is(const char *path, const char *data)
{
    char back[20001];
    FILE *f = fopen(path, "r");
    int ok;

    if (!f)
        return 0;
    ok = fread(back, 1, sizeof back, f) == 20000 && memcmp(back, data, 20000) == 0;
    fclose(f);
    return ok;
}

static void test_lossy_channel(void)
{
    char path[128], data[20000];
    int refused, k;

    snprintf(path, sizeof path, "/tmp/qga-hpux-parts.%d", (int)getpid());
    for (k = 0; k < 20000; k++)
        data[k] = (char)('a' + k % 26);

    /* Nothing lost: with and without checksums, the file is written whole. */
    CHECK(write_file(path, data, 0, 0, &refused) == 20000 && refused == 0);
    CHECK(file_is(path, data));
    CHECK(write_file(path, data, 1, 0, &refused) == 20000 && refused == 0);
    CHECK(file_is(path, data));

    /* 16 characters lost, which leave valid base64 in the part and in buf-b64: without checksums the
     * agent writes 9 bytes too few and says nothing; with them it refuses the part, which is sent
     * again, and the file is whole. */
    CHECK(write_file(path, data, 0, 16, &refused) == 19991 && refused == 0);
    CHECK(!file_is(path, data));
    CHECK(write_file(path, data, 1, 16, &refused) == 20000 && refused == 1);
    CHECK(file_is(path, data));
    unlink(path);
}

static void test_info(void)
{
    const char *err = NULL;
    char *got = reply("{\"execute\":\"guest-info\"}", 24);
    json *j = json_parse(got, strlen(got), &err);
    json *sums = j ? json_obj_get(json_obj_get(j, "return"), QGA_PART_CHECKSUMS) : NULL;

    /* guest-info says which checksums are checked: how a host tells this agent from 0.1.0. */
    CHECK(sums && sums->type == J_ARR && sums->n == 1 && strcmp(sums->items[0]->s, "crc32") == 0);
    {
        json *v = j ? json_obj_get(json_obj_get(j, "return"), "version") : NULL;

        CHECK(v && v->type == J_STR && strcmp(v->s, QGA_VERSION) == 0);
    }
    json_free(j);
    free(got);
    CHECK(qga_crc32((const unsigned char *)"", 0) == 0);
    CHECK(qga_crc32((const unsigned char *)"123456789", 9) == 0xCBF43926UL);
}

int main(void)
{
    qga_protocol_register();
    qga_file_register();
    qga_dispatch_register();
    test_info();
    test_lossy_channel();
    printf("test_hpux: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
