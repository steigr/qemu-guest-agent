/*
 * Host tests of the AIX agent's portable code (tests/Makefile): the agent's own self-test
 * (selftest.c) but for its checks of what only AIX has, which --self-test runs in the guest, and
 * then what the self-test leaves out of guest-request-part and the log's pause.
 */
#include "../selftest.c"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

char qga_self_path[1024];

/* Whether in_parts gives each part its "crc32", as dompteur does for an agent that lists it. */
static int with_crc = 0;

/* The request line, cut into parts of size bytes, sent as dompteur sends one; returns the reply to
 * the last part. */
static char *in_parts(const char *line, size_t size)
{
    size_t len = strlen(line), off = 0;
    static char last[65536];

    while (off < len || off == 0) {
        size_t n = len - off < size ? len - off : size;
        sbuf enc, req, out;

        sb_init(&enc);
        sb_init(&req);
        sb_init(&out);
        base64_encode((const unsigned char *)line + off, n, &enc);
        sb_puts(&req, "{\"execute\":\"guest-request-part\",\"arguments\":{");
        if (with_crc) {
            char sum[32];

            sprintf(sum, "\"crc32\":%lu,", qga_crc32((const unsigned char *)line + off, n));
            sb_puts(&req, sum);
        }
        sb_puts(&req, "\"data\":\"");
        sb_puts(&req, sb_cstr(&enc));
        sb_puts(&req, off == 0 ? "\",\"first\":true" : "\",\"first\":false");
        sb_puts(&req, off + n == len ? ",\"last\":true}}" : ",\"last\":false}}");
        CHECK(req.len < 4096);          /* the rule the parts are for */
        qga_handle(req.p, req.len, &out);
        if (off + n < len)
            CHECK(strcmp(sb_cstr(&out), "{\"return\":{}}\n") == 0);
        else
            snprintf(last, sizeof last, "%s", sb_cstr(&out));
        sb_free(&enc);
        sb_free(&req);
        sb_free(&out);
        off += n;
        if (len == 0)
            break;
    }
    return last;
}

static void test_parts(void)
{
    char path[128], *req, *got;
    sbuf data, enc;
    size_t k;
    int pass;
    FILE *f;

    /* A guest-file-write of 20 KB, which is 27 KB of base64: the line no host may send to AIX. */
    snprintf(path, sizeof path, "/tmp/qga-aix-parts.%d", (int)getpid());
    sb_init(&data);
    for (k = 0; k < 20000; k++)
        sb_putc(&data, 'a' + (int)(k % 26));
    sb_init(&enc);
    base64_encode((const unsigned char *)data.p, data.len, &enc);
    req = (char *)qga_xmalloc(enc.len + 512);
    if (!req)
        return;
    /* Twice: without checksums, and with them. */
    for (pass = 0; pass < 2; pass++) {
        with_crc = pass;
        sprintf(req, "{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"%s\",\"mode\":\"w\"}}", path);
        got = in_parts(req, 2048);
        CHECK(strncmp(got, "{\"return\":", 10) == 0);
        {
            long handle = atol(got + 10);

            sprintf(req, "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%ld,\"buf-b64\":\"%s\"}}",
                    handle, sb_cstr(&enc));
            got = in_parts(req, 2048);
            CHECK(strstr(got, "\"count\":20000") != NULL);
            sprintf(req, "{\"execute\":\"guest-file-close\",\"arguments\":{\"handle\":%ld}}", handle);
            got = in_parts(req, 2048);
            CHECK(strcmp(got, "{\"return\":{}}\n") == 0);
        }
        f = fopen(path, "r");
        CHECK(f != NULL);
        if (f) {
            char back[20001];

            CHECK(fread(back, 1, sizeof back, f) == 20000 && memcmp(back, data.p, 20000) == 0);
            fclose(f);
        }
        unlink(path);
    }
    with_crc = 0;

    /* The id of the whole request comes back with its reply; a request of one part is one. */
    got = in_parts("{\"execute\":\"guest-ping\",\"id\":\"x7\"}", 5);
    CHECK(strcmp(got, "{\"return\":{},\"id\":\"x7\"}\n") == 0);
    got = in_parts("{\"execute\":\"guest-sync-delimited\",\"arguments\":{\"id\":9}}", 4000);
    CHECK(strcmp(got, "\xff{\"return\":9}\n") == 0);
    /* What the parts make is a request like any other, and its errors are its own. */
    got = in_parts("{\"execute\":\"guest-nope\"}", 7);
    CHECK(strstr(got, "CommandNotFound") != NULL);
    got = in_parts("{\"execute\":", 4);
    CHECK(strstr(got, "JSON parse error") != NULL);
    /* Wrong types. */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":1}}",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"Invalid parameter type for 'data', expected: string\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"\",\"last\":1}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"'first' and 'last' must be booleans\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"\",\"first\":true,\"last\":true}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"the request in parts is empty\"}}\n"));
    /* Past 1 MiB, the request is dropped and said to be too long. */
    {
        sbuf big;
        char *line;
        int ok = 1;

        sb_init(&big);
        for (k = 0; k < 600 * 1024; k++)
            sb_putc(&big, 'x');
        sb_init(&enc);
        base64_encode((const unsigned char *)big.p, big.len, &enc);
        line = (char *)qga_xmalloc(enc.len + 200);
        if (!line)
            return;
        sprintf(line, "{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"%s\",\"first\":true}}", sb_cstr(&enc));
        ok = ok && reply_is(line, "{\"return\":{}}\n");
        sprintf(line, "{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"%s\",\"last\":true}}", sb_cstr(&enc));
        ok = ok && reply_is(line, "{\"error\":{\"class\":\"GenericError\","
                                  "\"desc\":\"the request is longer than 1048576 bytes\"}}\n");
        CHECK(ok);
        free(line);
        sb_free(&big);
        sb_free(&enc);
    }
    free(req);
    sb_free(&data);
}

/* While the filesystems are frozen the log writes nothing. */
static void test_log_pause(void)
{
    char path[128], buf[4096];
    FILE *f;
    size_t n;

    snprintf(path, sizeof path, "/tmp/qga-aix-log.%d", (int)getpid());
    qga_log_open(path);
    qga_log("before %d", 1);
    qga_log_pause(1);
    qga_log("while frozen");
    qga_log_pause(0);
    qga_log("after %d", 2);
    f = fopen(path, "r");
    CHECK(f != NULL);
    if (f) {
        n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = '\0';
        fclose(f);
        CHECK(strstr(buf, "before 1") != NULL && strstr(buf, "after 2") != NULL);
        CHECK(strstr(buf, "while frozen") == NULL);
    }
    unlink(path);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);           /* as the agent's main() does */
    test_json();
    test_base64();
    test_dispatch();
    qga_file_register();
    qga_exec_register();
    qga_ssh_register();
    test_file();
    test_exec();
    test_session();
    test_parts();
    test_log_pause();
    printf("test_host: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
