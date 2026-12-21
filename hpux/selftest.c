#include "selftest.h"
#include <stdlib.h>
#include "transport/logstream.h"

#include "core/base64.h"
#include "core/dispatch.h"
#include "core/json.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks = 0;
static int failures = 0;

#define CHECK(cond) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void roundtrip(const char *in, const char *expect)
{
    const char *err;
    json *j = json_parse(in, strlen(in), &err);
    sbuf b;

    CHECK(j != NULL);
    if (!j)
        return;
    sb_init(&b);
    json_serialize(j, &b);
    CHECK(strcmp(sb_cstr(&b), expect) == 0);
    if (strcmp(sb_cstr(&b), expect) != 0)
        printf("  got %s, want %s\n", sb_cstr(&b), expect);
    sb_free(&b);
    json_free(j);
}

static void bad(const char *in)
{
    const char *err = NULL;
    json *j = json_parse(in, strlen(in), &err);

    CHECK(j == NULL && err != NULL);
    if (j)
        printf("  accepted: %s\n", in);
    json_free(j);
}

static void test_json(void)
{
    char deep[200];
    int k;
    json *j;
    const char *err;

    roundtrip("{\"a\":[1,-2,true,false,null],\"b\":\"x\"}",
              "{\"a\":[1,-2,true,false,null],\"b\":\"x\"}");
    roundtrip("  [ ]  ", "[]");
    roundtrip("\"a\\n\\t\\\"\\\\\\/\\u0001\"", "\"a\\n\\t\\\"\\\\/\\u0001\"");
    roundtrip("\"\\u00e4\\ud83d\\ude00\"", "\"\xc3\xa4\xf0\x9f\x98\x80\"");
    roundtrip("9223372036854775807", "9223372036854775807");
    roundtrip("-9223372036854775807", "-9223372036854775807");
    roundtrip("0.5", "0.5");
    roundtrip("{\"k\":1,\"k\":2}", "{\"k\":2}");

    bad("");
    bad("{");
    bad("[1,]");
    bad("{\"a\" 1}");
    bad("{'a':1}");
    bad("01x");
    bad("1.");
    bad("\"\\ud800\"");
    bad("\"\\u0000\"");
    bad("\"unterminated");
    bad("{} {}");
    bad("tru");

    for (k = 0; k < 100; k++)
        deep[k] = '[';
    deep[100] = '\0';
    bad(deep);

    j = json_parse("18446744073709551615", 20, &err);   /* overflows int64 */
    CHECK(j && j->type == J_REAL);
    json_free(j);
}

static void b64(const char *plain, const char *enc)
{
    sbuf e, d;

    sb_init(&e);
    sb_init(&d);
    base64_encode((const unsigned char *)plain, strlen(plain), &e);
    CHECK(strcmp(sb_cstr(&e), enc) == 0);
    CHECK(base64_decode(enc, strlen(enc), &d) == 0);
    CHECK(d.len == strlen(plain) && memcmp(d.p ? d.p : "", plain, d.len) == 0);
    sb_free(&e);
    sb_free(&d);
}

static void test_base64(void)
{
    sbuf d;
    unsigned char all[256];
    sbuf e;
    int k;

    b64("", "");
    b64("f", "Zg==");
    b64("fo", "Zm8=");
    b64("foo", "Zm9v");
    b64("foob", "Zm9vYg==");
    b64("fooba", "Zm9vYmE=");
    b64("foobar", "Zm9vYmFy");

    sb_init(&d);
    CHECK(base64_decode("Zg=", 3, &d) == -1);
    sb_reset(&d);
    CHECK(base64_decode("Zg=x", 4, &d) == -1);
    sb_reset(&d);
    CHECK(base64_decode("Z*==", 4, &d) == -1);
    sb_reset(&d);
    CHECK(base64_decode("Zh==", 4, &d) == -1);      /* non-zero pad bits */
    sb_free(&d);

    for (k = 0; k < 256; k++)
        all[k] = (unsigned char)k;
    sb_init(&e);
    sb_init(&d);
    base64_encode(all, sizeof all, &e);
    CHECK(base64_decode(e.p, e.len, &d) == 0);
    CHECK(d.len == 256 && memcmp(d.p, all, 256) == 0);
    sb_free(&e);
    sb_free(&d);
}

static int reply_is(const char *req, const char *expect)
{
    sbuf out;
    int ok;

    sb_init(&out);
    qga_handle(req, strlen(req), &out);
    ok = strcmp(sb_cstr(&out), expect) == 0;
    if (!ok)
        printf("  req %s\n  got %s  want %s", req, sb_cstr(&out), expect);
    sb_free(&out);
    return ok;
}

static void test_dispatch(void)
{
    sbuf out;
    const char *err;
    json *j, *cmds;

    qga_protocol_register();

    CHECK(reply_is("{\"execute\":\"guest-ping\"}", "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-ping\",\"id\":\"abc\"}",
                   "{\"return\":{},\"id\":\"abc\"}\n"));
    CHECK(reply_is("{\"execute\":\"guest-sync\",\"arguments\":{\"id\":123456789012}}",
                   "{\"return\":123456789012}\n"));
    CHECK(reply_is("{\"execute\":\"guest-sync\"}",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"Parameter 'id' is missing\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-sync\",\"arguments\":{\"id\":\"x\"}}",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"Invalid parameter type for 'id', expected: integer\"}}\n"));
    CHECK(reply_is("{\"execute\":\"nope\"}",
                   "{\"error\":{\"class\":\"CommandNotFound\","
                   "\"desc\":\"The command nope has not been found\"}}\n"));
    CHECK(reply_is("{\"foo\":1}",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"Dictionary missing 'execute' key\"}}\n"));
    CHECK(reply_is("[1]",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"Dictionary missing 'execute' key\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-ping\",\"arguments\":3}",
                   "{\"error\":{\"class\":\"GenericError\","
                   "\"desc\":\"'arguments' must be an object\"}}\n"));

    /* guest-sync-delimited: 0xFF precedes exactly this one response. */
    CHECK(reply_is("{\"execute\":\"guest-sync-delimited\",\"arguments\":{\"id\":7}}",
                   "\xff{\"return\":7}\n"));
    CHECK(reply_is("{\"execute\":\"guest-ping\"}", "{\"return\":{}}\n"));

    /* guest-info advertises every registered command. */
    sb_init(&out);
    qga_handle("{\"execute\":\"guest-info\"}", 24, &out);
    j = json_parse(out.p, out.len, &err);
    CHECK(j != NULL);
    if (j) {
        json *ret = json_obj_get(j, "return");
        cmds = json_obj_get(ret, "supported_commands");
        CHECK(cmds && cmds->type == J_ARR && cmds->n == qga_ncommands());
        CHECK(json_obj_get(ret, "version") != NULL);
        /* and the checksums a part of a request may carry: crc32 */
        cmds = json_obj_get(ret, QGA_PART_CHECKSUMS);
        CHECK(cmds && cmds->type == J_ARR && cmds->n == 1 && cmds->items[0]->type == J_STR &&
              strcmp(cmds->items[0]->s, "crc32") == 0);
        json_free(j);
    }
    sb_free(&out);
}

/* Runs one request and returns the parsed reply's "return" member (caller frees the
 * whole reply via *keep), or NULL after printing the reply if it was an error. */
static json *call(const char *req, json **keep)
{
    sbuf out;
    const char *err;
    json *j, *r;

    sb_init(&out);
    qga_handle(req, strlen(req), &out);
    j = json_parse(out.p, out.len, &err);
    sb_free(&out);
    *keep = j;
    r = j ? json_obj_get(j, "return") : NULL;
    if (!r)
        printf("  request %s failed\n", req);
    return r;
}

static void test_file(void)
{
    const char *path = "/tmp/qemu-guest-agent-selftest.bin";
    char req[512];
    json *keep, *r;
    qga_i64 h;
    unsigned char all[256];
    sbuf enc;
    int k;

    for (k = 0; k < 256; k++)
        all[k] = (unsigned char)k;
    sb_init(&enc);
    base64_encode(all, sizeof all, &enc);

    sprintf(req, "{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"%s\",\"mode\":\"w+\"}}", path);
    r = call(req, &keep);
    CHECK(r && r->type == J_INT);
    if (!r) {
        json_free(keep);
        sb_free(&enc);
        return;
    }
    h = r->i;
    json_free(keep);

    sprintf(req, "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%lld,\"buf-b64\":\"%s\"}}",
            h, sb_cstr(&enc));
    r = call(req, &keep);
    CHECK(r && json_obj_get(r, "count") && json_obj_get(r, "count")->i == 256);
    json_free(keep);

    sprintf(req, "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,\"offset\":10,\"whence\":0}}", h);
    r = call(req, &keep);
    CHECK(r && json_obj_get(r, "position") && json_obj_get(r, "position")->i == 10);
    json_free(keep);

    sprintf(req, "{\"execute\":\"guest-file-read\",\"arguments\":{\"handle\":%lld,\"count\":1000}}", h);
    r = call(req, &keep);
    CHECK(r && json_obj_get(r, "count")->i == 246 && json_obj_get(r, "eof")->b == 1);
    {
        sbuf dec;
        json *b = r ? json_obj_get(r, "buf-b64") : NULL;

        sb_init(&dec);
        CHECK(b && base64_decode(b->s, strlen(b->s), &dec) == 0 &&
              dec.len == 246 && memcmp(dec.p, all + 10, 246) == 0);
        sb_free(&dec);
    }
    json_free(keep);

    sprintf(req, "{\"execute\":\"guest-file-flush\",\"arguments\":{\"handle\":%lld}}", h);
    r = call(req, &keep);
    CHECK(r != NULL);
    json_free(keep);
    sprintf(req, "{\"execute\":\"guest-file-close\",\"arguments\":{\"handle\":%lld}}", h);
    r = call(req, &keep);
    CHECK(r != NULL);
    json_free(keep);

    CHECK(reply_is("{\"execute\":\"guest-file-read\",\"arguments\":{\"handle\":999}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"handle \\\"999\\\" has not been found\"}}\n"));
    unlink(path);
    sb_free(&enc);
}

static void test_exec(void)
{
    json *keep, *r;
    qga_i64 pid;
    int k, exited = 0;
    sbuf dec;
    json *o;

    /* stdin is passed through, stdout and stderr captured separately, exit code reported. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\","
             "\"arg\":[\"-c\",\"cat; echo err >&2; exit 3\"],\"input-data\":\"aGVsbG8=\","
             "\"capture-output\":true}}", &keep);
    CHECK(r && json_obj_get(r, "pid"));
    if (!r) {
        json_free(keep);
        return;
    }
    pid = json_obj_get(r, "pid")->i;
    json_free(keep);

    for (k = 0; k < 100 && !exited; k++) {
        char req[128];

        qga_poll_service();
        sprintf(req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
        r = call(req, &keep);
        if (r && json_obj_get(r, "exited")->b) {
            exited = 1;
            o = r;
            CHECK(json_obj_get(o, "exitcode") && json_obj_get(o, "exitcode")->i == 3);
            sb_init(&dec);
            CHECK(base64_decode(json_obj_get(o, "out-data")->s, strlen(json_obj_get(o, "out-data")->s), &dec) == 0
                  && dec.len == 5 && memcmp(dec.p, "hello", 5) == 0);
            sb_reset(&dec);
            CHECK(base64_decode(json_obj_get(o, "err-data")->s, strlen(json_obj_get(o, "err-data")->s), &dec) == 0
                  && dec.len == 4 && memcmp(dec.p, "err\n", 4) == 0);
            sb_free(&dec);
        }
        json_free(keep);
        if (!exited)
            usleep(20000);
    }
    CHECK(exited);

    /* Missing binary: strict mode fails the request... */
    qga_exec_strict = 1;
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/nonexistent/x\"}}", &keep);
    CHECK(r == NULL);
    json_free(keep);
    qga_exec_strict = 0;

    /* ...the default reports exit 127 with the reason on stderr. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/nonexistent/x\",\"capture-output\":true}}", &keep);
    CHECK(r && json_obj_get(r, "pid"));
    if (r) {
        char req[128];

        pid = json_obj_get(r, "pid")->i;
        json_free(keep);
        exited = 0;
        for (k = 0; k < 100 && !exited; k++) {
            sprintf(req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
            r = call(req, &keep);
            if (r && json_obj_get(r, "exited")->b) {
                exited = 1;
                CHECK(json_obj_get(r, "exitcode") && json_obj_get(r, "exitcode")->i == 127);
                CHECK(strlen(json_obj_get(r, "err-data")->s) > 0);
            }
            json_free(keep);
            if (!exited)
                usleep(20000);
        }
        CHECK(exited);
    }

    /* Death by signal. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"kill -9 $$\"]}}", &keep);
    CHECK(r != NULL);
    if (r) {
        char req[128];

        pid = json_obj_get(r, "pid")->i;
        json_free(keep);
        exited = 0;
        for (k = 0; k < 100 && !exited; k++) {
            sprintf(req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
            r = call(req, &keep);
            if (r && json_obj_get(r, "exited")->b) {
                exited = 1;
                CHECK(json_obj_get(r, "signal") && json_obj_get(r, "signal")->i == 9);
            }
            json_free(keep);
            if (!exited)
                usleep(20000);
        }
        CHECK(exited);
    }

    /* A child whose status the kernel threw away, as it does while SIGCHLD is ignored, is over: an
     * error, and not "exited": false for ever. A kernel that keeps the status all the same answers
     * as usual, which is as good. The pid is forgotten either way. */
    {
        void (*was)() = (void (*)())signal(SIGCHLD, SIG_IGN);

        r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"exit 0\"]}}", &keep);
        CHECK(r != NULL);
        if (r) {
            char req[128];
            int over = 0;

            pid = json_obj_get(r, "pid")->i;
            json_free(keep);
            sprintf(req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
            for (k = 0; k < 250 && !over; k++) {
                r = call(req, &keep);
                over = !r || json_obj_get(r, "exited")->b;
                json_free(keep);
                if (!over)
                    usleep(20000);
            }
            CHECK(over);
            r = call(req, &keep);
            CHECK(r == NULL);                               /* forgotten */
        }
        json_free(keep);
        signal(SIGCHLD, (void (*)())was);
    }
}

static void test_system(void)
{
    json *keep, *r;

    r = call("{\"execute\":\"guest-get-host-name\"}", &keep);
    CHECK(r && json_obj_get(r, "host-name") && json_obj_get(r, "host-name")->s[0]);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-time\"}", &keep);
    CHECK(r && r->type == J_INT && r->i > 1000000000LL * 1000000000LL);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-load\"}", &keep);
    CHECK(r && json_obj_get(r, "load1m"));
    json_free(keep);
    r = call("{\"execute\":\"guest-get-vcpus\"}", &keep);
    CHECK(r && r->type == J_ARR && r->n >= 1);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-fsinfo\"}", &keep);
    CHECK(r && r->type == J_ARR && r->n >= 1);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-osinfo\"}", &keep);
    CHECK(r && json_obj_get(r, "kernel-release"));
    json_free(keep);
    r = call("{\"execute\":\"guest-get-timezone\"}", &keep);
    CHECK(r && json_obj_get(r, "offset"));
    json_free(keep);
    r = call("{\"execute\":\"guest-network-get-interfaces\"}", &keep);
    CHECK(r && r->type == J_ARR && r->n >= 1);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-users\"}", &keep);
    CHECK(r && r->type == J_ARR);
    json_free(keep);
}

static void test_hw_freeze(void)
{
    json *keep, *r;

    r = call("{\"execute\":\"guest-get-memory-block-info\"}", &keep);
    CHECK(r && json_obj_get(r, "size") && json_obj_get(r, "size")->i > 0);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-memory-blocks\"}", &keep);
    CHECK(r && r->type == J_ARR && r->n >= 1);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-cpustats\"}", &keep);
    CHECK(r && r->type == J_ARR && r->n >= 1 && json_obj_get(r->items[0], "idle"));
    json_free(keep);
    r = call("{\"execute\":\"guest-get-disks\"}", &keep);
    CHECK(r && r->type == J_ARR);
    json_free(keep);
    r = call("{\"execute\":\"guest-get-diskstats\"}", &keep);
    CHECK(r && r->type == J_ARR);
    json_free(keep);

    /* Freeze state machine: thawed -> frozen -> thawed, file/exec refused while frozen. */
    CHECK(reply_is("{\"execute\":\"guest-fsfreeze-status\"}", "{\"return\":\"thawed\"}\n"));
    r = call("{\"execute\":\"guest-fsfreeze-freeze\"}", &keep);
    CHECK(r && r->type == J_INT);
    json_free(keep);
    CHECK(reply_is("{\"execute\":\"guest-fsfreeze-status\"}", "{\"return\":\"frozen\"}\n"));
    CHECK(reply_is("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/true\"}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"Command guest-exec has been disabled: "
                   "the command is not allowed while the filesystem is frozen\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-ping\"}", "{\"return\":{}}\n"));
    r = call("{\"execute\":\"guest-fsfreeze-freeze\"}", &keep);
    CHECK(r == NULL);
    json_free(keep);
    r = call("{\"execute\":\"guest-fsfreeze-thaw\"}", &keep);
    CHECK(r && r->type == J_INT);
    json_free(keep);
    CHECK(reply_is("{\"execute\":\"guest-fsfreeze-status\"}", "{\"return\":\"thawed\"}\n"));
    CHECK(reply_is("{\"execute\":\"guest-fsfreeze-thaw\"}", "{\"return\":0}\n"));
}

static void append_file(const char *path, const char *text, int truncate_first)
{
    FILE *f = fopen(path, truncate_first ? "w" : "a");

    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* The log stream's tail: new lines, a partial line held back, a rotation, and a start part-way
 * into a big file cut at a line's start. */
static void test_logstream(void)
{
    char path[256], moved[300];
    ls_tail t;
    sbuf o;
    int k;

    sprintf(path, "%s/qga-selftest-log.%d", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    sprintf(moved, "%s.0", path);
    sb_init(&o);
    append_file(path, "old one\nold two\n", 1);
    ls_tail_init(&t, path);
    CHECK(ls_tail_poll(&t, &o) == 16 && strcmp(sb_cstr(&o), "old one\nold two\n") == 0);
    sb_reset(&o);
    append_file(path, "new\npart", 0);
    CHECK(ls_tail_poll(&t, &o) == 4 && strcmp(sb_cstr(&o), "new\n") == 0);
    sb_reset(&o);
    append_file(path, "ial\n", 0);
    CHECK(ls_tail_poll(&t, &o) == 8 && strcmp(sb_cstr(&o), "partial\n") == 0);
    sb_reset(&o);
    CHECK(ls_tail_poll(&t, &o) == 0);
    rename(path, moved);                    /* a rotation: a new file */
    append_file(path, "rotated\n", 1);
    CHECK(ls_tail_poll(&t, &o) == 8 && strcmp(sb_cstr(&o), "rotated\n") == 0);
    ls_tail_free(&t);
    sb_reset(&o);
    append_file(path, "", 1);
    for (k = 0; k < 2000; k++)
        append_file(path, "0123456789012345678901234567890123456789012345678901234567890123456789\n", 0);
    ls_tail_init(&t, path);
    ls_tail_poll(&t, &o);
    CHECK(o.len > 0 && o.len <= QGA_LOG_HISTORY && o.p[0] == '0' && o.len % 71 == 0);
    ls_tail_free(&t);
    sb_free(&o);
    unlink(path);
    unlink(moved);
}

/* Reads session pid until its output holds want (NULL: until it exits), at most polls reads 20 ms
 * apart. Appends what it read to out and err; *code is the exit code, 128 + a signal, or -1 while it
 * runs. */
static int session_wait(qga_i64 pid, const char *want, sbuf *out, sbuf *err, int *code, int polls)
{
    int k;

    *code = -1;
    for (k = 0; k < polls; k++) {
        char req[160];
        json *keep, *r;
        int exited = 0;

        qga_poll_service();
        sprintf(req, "{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":%lld}}", pid);
        r = call(req, &keep);
        if (!r) {
            json_free(keep);
            return 0;
        }
        {
            json *o = json_obj_get(r, "out-data"), *e = json_obj_get(r, "err-data");

            if (o)
                base64_decode(o->s, strlen(o->s), out);
            if (e && err)
                base64_decode(e->s, strlen(e->s), err);
        }
        if (json_obj_get(r, "exited") && json_obj_get(r, "exited")->b) {
            exited = 1;
            if (json_obj_get(r, "exitcode"))
                *code = (int)json_obj_get(r, "exitcode")->i;
            else if (json_obj_get(r, "signal"))
                *code = 128 + (int)json_obj_get(r, "signal")->i;
        }
        json_free(keep);
        if (want && out->len && strstr(sb_cstr(out), want))
            return 1;
        if (exited)
            return want == NULL;
        usleep(20000);
    }
    return 0;
}

/* session_wait for ~10 s. */
static int session_until(qga_i64 pid, const char *want, sbuf *out, sbuf *err, int *code)
{
    return session_wait(pid, want, out, err, code, 500);
}

static qga_i64 session_start(const char *req)
{
    json *keep, *r = call(req, &keep);
    qga_i64 pid = r && json_obj_get(r, "pid") ? json_obj_get(r, "pid")->i : -1;

    json_free(keep);
    return pid;
}

static int session_send(qga_i64 pid, const char *b64, int eof)
{
    char req[256];
    json *keep, *r;
    int ok;

    sprintf(req, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld,\"input-data\":\"%s\"%s}}",
            pid, b64, eof ? ",\"eof\":true" : "");
    r = call(req, &keep);
    ok = r && json_obj_get(r, "closed") && !json_obj_get(r, "closed")->b;
    json_free(keep);
    return ok;
}

/* Sessions: a terminal of the size asked for, typed input echoed and read, a resize the command
 * hears, a pipe session's stdin to its end and stdout and stderr apart, and a signal. */
static void test_session(void)
{
    sbuf out, err;
    qga_i64 pid;
    int code, k;
    char req[256];
    json *keep, *r;

    sb_init(&out);
    sb_init(&err);

    /* A terminal: stdin is one, of 30 rows and 100 columns, and what is typed is echoed. */
    pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
                        "\"[ -t 0 ] && echo isatty; stty size; read x; echo got:$x; exit 5\"],"
                        "\"tty\":true,\"stdin\":true,\"rows\":30,\"cols\":100}}");
    CHECK(pid > 0);
    if (pid > 0) {
        CHECK(session_until(pid, "30 100", &out, NULL, &code));
        CHECK(strstr(sb_cstr(&out), "isatty") != NULL);
        CHECK(session_send(pid, "aGVsbG8K", 0));            /* "hello\n" */
        CHECK(session_until(pid, NULL, &out, NULL, &code));
        CHECK(strstr(sb_cstr(&out), "hello\r\n") != NULL);  /* the echo, through onlcr */
        CHECK(strstr(sb_cstr(&out), "got:hello") != NULL);
        CHECK(code == 5);
    }

    /* A resize reaches the command as SIGWINCH, and the size it reads is the new one. HP-UX's pty
     * now and then signals no one for a resize of its master (1 run in 10 on forgejo-runner-zoo's A400,
     * 2026-12-21: the command never ran its trap in 60 s, where a kill -WINCH of the same shell never
     * went astray in 30): so a resize that went unseen is followed by another, to a size of its own,
     * and the size the command read is the one that reached it. */
    sb_reset(&out);
    pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
                        "\"trap 'stty size; exit 0' WINCH; echo ready; while :; do sleep 1; done\"],"
                        "\"tty\":true,\"rows\":24,\"cols\":80}}");
    CHECK(pid > 0);
    if (pid > 0) {
        int n, seen = 0;
        char size[32];

        CHECK(session_until(pid, "ready", &out, NULL, &code));
        for (n = 0; n < 3 && !seen; n++) {
            if (n)
                printf("  the resize to %d %d went unseen; resizing again\n", 40 + n - 1, 132 + n - 1);
            sprintf(req, "{\"execute\":\"guest-exec-resize\",\"arguments\":{\"pid\":%lld,\"rows\":%d,\"cols\":%d}}",
                    pid, 40 + n, 132 + n);
            r = call(req, &keep);
            CHECK(r != NULL);
            json_free(keep);
            seen = session_wait(pid, NULL, &out, NULL, &code, 250);
        }
        CHECK(seen);
        sprintf(size, "%d %d", 40 + n - 1, 132 + n - 1);
        CHECK(strstr(sb_cstr(&out), size) != NULL);
        CHECK(code == 0);
    }

    /* Pipes: stdin to its end, stdout and stderr apart. */
    sb_reset(&out);
    pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
                        "\"cat; echo err >&2\"],\"stdin\":true}}");
    CHECK(pid > 0);
    if (pid > 0) {
        CHECK(session_send(pid, "YWJj", 0));                /* "abc" */
        CHECK(session_until(pid, "abc", &out, &err, &code));
        CHECK(session_send(pid, "ZGVm", 1));                /* "def", and the end */
        CHECK(session_until(pid, NULL, &out, &err, &code));
        CHECK(out.len == 6 && memcmp(out.p, "abcdef", 6) == 0);
        CHECK(err.len == 4 && memcmp(err.p, "err\n", 4) == 0);
        CHECK(code == 0);
        sprintf(req, "{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":%lld}}", pid);
        CHECK(call(req, &keep) == NULL);                    /* forgotten once read to the end */
        json_free(keep);
    }

    /* A signal reaches the command's process group. */
    sb_reset(&out);
    pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sleep\",\"arg\":[\"30\"],"
                        "\"stream\":true}}");
    CHECK(pid > 0);
    if (pid > 0) {
        sprintf(req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":15}}", pid);
        r = call(req, &keep);
        CHECK(r != NULL);
        json_free(keep);
        CHECK(session_until(pid, NULL, &out, NULL, &code));
        CHECK(code == 128 + 15);
    }

    /* qga_default_signals itself, in a child of its own that leaves by exit() (coverage is written
     * there, unlike in a child that execs): an ignored SIGINT is back at its default, a blocked
     * SIGQUIT unblocked. */
    {
        pid_t c;
        int st = 0;

        fflush(stdout);
        fflush(stderr);
        c = fork();
        if (c == 0) {
            sigset_t quit, now;
            int ok;

            signal(SIGINT, SIG_IGN);
            sigemptyset(&quit);
            sigaddset(&quit, SIGQUIT);
            sigprocmask(SIG_BLOCK, &quit, NULL);
            qga_default_signals();
            ok = signal(SIGINT, SIG_DFL) == SIG_DFL;
            sigprocmask(SIG_SETMASK, NULL, &now);
            ok = ok && !sigismember(&now, SIGQUIT);
            exit(ok ? 0 : 1);
        }
        CHECK(c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    /* The agent's own signal state is not the command's: started from an rc script with SIGINT
     * ignored, ^C on the terminal and guest-exec-signal 2 still end the command; so does SIGQUIT,
     * though the agent blocks it. */
    {
        void (*was)(int) = signal(SIGINT, SIG_IGN);
        sigset_t quit, old;

        sigemptyset(&quit);
        sigaddset(&quit, SIGQUIT);
        sigprocmask(SIG_BLOCK, &quit, &old);

        sb_reset(&out);
        pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
                            "\"echo ready; exec sleep 30\"],\"tty\":true,\"stdin\":true}}");
        CHECK(pid > 0);
        if (pid > 0) {
            CHECK(session_until(pid, "ready", &out, NULL, &code));
            CHECK(session_send(pid, "Aw==", 0));            /* ^C */
            CHECK(session_until(pid, NULL, &out, NULL, &code));
            CHECK(code == 128 + SIGINT);
        }
        for (k = 0; k < 2; k++) {
            int sig = k ? SIGQUIT : SIGINT;

            pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sleep\","
                                "\"arg\":[\"30\"],\"stream\":true}}");
            CHECK(pid > 0);
            if (pid > 0) {
                sprintf(req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":%d}}",
                        pid, sig);
                r = call(req, &keep);
                CHECK(r != NULL);
                json_free(keep);
                CHECK(session_until(pid, NULL, &out, NULL, &code));
                CHECK(code == 128 + sig);
            }
        }
        sigprocmask(SIG_SETMASK, &old, NULL);
        signal(SIGINT, was);
    }

    /* What is not a session is told so. */
    CHECK(reply_is("{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":999999}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"PID 999999 does not exist\"}}\n"));
    sb_free(&out);
    sb_free(&err);
}

/* guest-request-part: a request in base64 pieces, each part answered, the last with the request's
 * own reply; a part that comes alone with "last" is a whole request; a bad part is refused and
 * leaves what came before it. */
static void test_parts(void)
{
    /* {"execute":"guest-sync","arguments":{"id":42}} in three pieces */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJleGVjdXRlIjoi\",\"first\":true,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"Z3Vlc3Qtc3luYyIsImFyZ3VtZW50cyI6\",\"first\":false,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJpZCI6NDJ9fQ==\",\"first\":false,\"last\":true}}",
                   "{\"return\":42}\n"));
    /* one part, first and last at once: {"execute":"guest-ping"} */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJleGVjdXRlIjoiZ3Vlc3QtcGluZyJ9\",\"first\":true,\"last\":true}}",
                   "{\"return\":{}}\n"));
    /* a first part drops what came before it */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"Z2FyYmFnZQ==\",\"first\":true,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJleGVjdXRlIjoiZ3Vlc3QtcGluZyJ9\",\"first\":true,\"last\":true}}",
                   "{\"return\":{}}\n"));
    /* a bad part is refused and leaves what came before it, for the part to be sent again */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJleGVjdXRlIjoi\",\"first\":true,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"!!\",\"first\":false,\"last\":true}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"invalid base64 in 'data'\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"Z3Vlc3QtcGluZyJ9\",\"first\":false,\"last\":true}}",
                   "{\"return\":{}}\n"));
    /* With a checksum ("crc32" of what "data" decodes to), as dompteur sends parts to an agent whose
     * guest-info lists it: the same request, checked. */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":1045975938,\"data\":\"eyJleGVjdXRlIjoi\",\"first\":true,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":2019098313,\"data\":\"Z3Vlc3Qtc3luYyIsImFyZ3VtZW50cyI6\",\"first\":false,\"last\":false}}",
                   "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":3155115890,\"data\":\"eyJpZCI6NDJ9fQ==\",\"first\":false,\"last\":true}}",
                   "{\"return\":42}\n"));
    /* A part that lost four characters is still valid base64 ("guest-c\",\"arguments\":"): only its
     * checksum gives it away. It is refused and leaves what came before it, and the part sent again
     * completes the request. */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":1045975938,\"data\":\"eyJleGVjdXRlIjoi\",\"first\":true,\"last\":false}}", "{\"return\":{}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":2019098313,\"data\":\"Z3Vlc3QtYyIsImFyZ3VtZW50cyI6\",\"first\":false,\"last\":false}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"part checksum mismatch: "
                   "'data' has crc32 2323538203, the part says 2019098313\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":2019098313,\"data\":\"Z3Vlc3Qtc3luYyIsImFyZ3VtZW50cyI6\",\"first\":false,\"last\":false}}", "{\"return\":{}}\n"));
    /* Once a part had a checksum, a later part without one is refused, and so is one that is not a
     * crc32; neither drops what came before. */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJpZCI6NDJ9fQ==\",\"first\":false,\"last\":true}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"part checksum missing: "
                   "an earlier part of the request had a crc32\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":-1,\"data\":\"eyJpZCI6NDJ9fQ==\",\"first\":false,\"last\":true}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"part checksum invalid: "
                   "'crc32' must be an integer from 0 to 4294967295\"}}\n"));
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"crc32\":3155115890,\"data\":\"eyJpZCI6NDJ9fQ==\",\"first\":false,\"last\":true}}", "{\"return\":42}\n"));
    /* A first part without one starts a request that is not checked. */
    CHECK(reply_is("{\"execute\":\"guest-request-part\",\"arguments\":{\"data\":\"eyJleGVjdXRlIjoiZ3Vlc3QtcGluZyJ9\",\"first\":true,\"last\":true}}", "{\"return\":{}}\n"));
    CHECK(qga_crc32((const unsigned char *)"123456789", 9) == 0xCBF43926UL);
}

/* guest-network-get-listeners: sshd, which every test system runs, listens on 22. */
static void test_listeners(void)
{
    json *keep, *r = call("{\"execute\":\"guest-network-get-listeners\"}", &keep);
    json *l = r ? json_obj_get(r, "listeners") : NULL;
    size_t k;
    int ssh = 0;

    CHECK(l && l->type == J_ARR && json_obj_get(r, "interfaces"));
    for (k = 0; l && k < l->n; k++) {
        json *port = json_obj_get(l->items[k], "port"), *proto = json_obj_get(l->items[k], "protocol");

        if (port && proto && port->i == 22 && strcmp(proto->s, "tcp") == 0)
            ssh = 1;
    }
    if (access("/opt/ssh/sbin/sshd", X_OK) == 0 || access("/usr/sbin/sshd", X_OK) == 0)
        CHECK(ssh);
    json_free(keep);
}

int qga_selftest(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);   /* a test that hangs is seen where it hangs */
    test_json();
    test_base64();
    test_dispatch();
    qga_file_register();
    qga_exec_register();
    qga_system_register();
    qga_hw_register();
    qga_freeze_register();
    qga_ssh_register();
    qga_user_register();
    qga_netstat_register();
    qga_dispatch_register();
    test_file();
    test_exec();
    test_session();
    test_parts();
    test_listeners();
    test_system();
    test_hw_freeze();
    test_logstream();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
