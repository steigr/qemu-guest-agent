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
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>

#include "commands/pty.h"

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
     * as usual, which is as good. The pid is forgotten either way, and what a session's command
     * wrote is still read first. */
    {
        void (*was)() = (void (*)())signal(SIGCHLD, SIG_IGN);
        int stream;

        for (stream = 0; stream < 2; stream++) {
            char req[160];
            int over = 0, wrote = 0;

            sprintf(req, "{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\","
                         "\"arg\":[\"-c\",\"echo out\"],\"stream\":%s}}", stream ? "true" : "false");
            r = call(req, &keep);
            CHECK(r != NULL);
            if (!r) {
                json_free(keep);
                continue;
            }
            pid = json_obj_get(r, "pid")->i;
            json_free(keep);
            sprintf(req, "{\"execute\":\"guest-exec-%s\",\"arguments\":{\"pid\":%lld}}",
                    stream ? "read" : "status", pid);
            for (k = 0; k < 250 && !over; k++) {
                r = call(req, &keep);
                over = !r || json_obj_get(r, "exited")->b;
                if (r && json_obj_get(r, "out-data") && strcmp(json_obj_get(r, "out-data")->s, "b3V0Cg==") == 0)
                    wrote = 1;
                json_free(keep);
                if (!over)
                    usleep(20000);
            }
            CHECK(over);
            CHECK(!stream || wrote);
            r = call(req, &keep);
            CHECK(r == NULL);                               /* forgotten */
            json_free(keep);
        }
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

/* A terminal's size as the command sees it: IRIX's stty has no `size`, and says it in its -a. */
#ifdef __sgi
#define STTY_SIZE "stty -a | sed -n 1p"
#define SIZE_30_100 "30 rows; 100 columns"
#define SIZE_40_132 "40 rows; 132 columns"
#else
#define STTY_SIZE "stty size"
#define SIZE_30_100 "30 100"
#define SIZE_40_132 "40 132"
#endif

/* Reads session pid until its output holds want (NULL: until it exits), at most ~10 s. Appends
 * what it read to out and err; *code is the exit code, 128 + a signal, or -1 while it runs. */
static int session_until(qga_i64 pid, const char *want, sbuf *out, sbuf *err, int *code)
{
    int k;

    *code = -1;
    for (k = 0; k < 500; k++) {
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
                        "\"[ -t 0 ] && echo isatty; " STTY_SIZE "; read x; echo got:$x; exit 5\"],"
                        "\"tty\":true,\"stdin\":true,\"rows\":30,\"cols\":100}}");
    CHECK(pid > 0);
    if (pid > 0) {
        CHECK(session_until(pid, SIZE_30_100, &out, NULL, &code));
        CHECK(strstr(sb_cstr(&out), "isatty") != NULL);
        CHECK(session_send(pid, "aGVsbG8K", 0));            /* "hello\n" */
        CHECK(session_until(pid, NULL, &out, NULL, &code));
        CHECK(strstr(sb_cstr(&out), "hello\r\n") != NULL);  /* the echo, through onlcr */
        CHECK(strstr(sb_cstr(&out), "got:hello") != NULL);
        CHECK(code == 5);
    }

    /* A resize reaches the command as SIGWINCH, and the size it reads is the new one. */
    sb_reset(&out);
    pid = session_start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
                        "\"trap '" STTY_SIZE "; exit 0' WINCH; echo ready; while :; do sleep 1; done\"],"
                        "\"tty\":true,\"rows\":24,\"cols\":80}}");
    CHECK(pid > 0);
    if (pid > 0) {
        CHECK(session_until(pid, "ready", &out, NULL, &code));
        sprintf(req, "{\"execute\":\"guest-exec-resize\",\"arguments\":{\"pid\":%lld,\"rows\":40,\"cols\":132}}", pid);
        r = call(req, &keep);
        CHECK(r != NULL);
        json_free(keep);
        CHECK(session_until(pid, NULL, &out, NULL, &code));
        CHECK(strstr(sb_cstr(&out), SIZE_40_132) != NULL);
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
            ok = (void (*)())signal(SIGINT, SIG_DFL) == (void (*)())SIG_DFL;
            sigprocmask(SIG_SETMASK, NULL, &now);
            ok = ok && !sigismember(&now, SIGQUIT);
            exit(ok ? 0 : 1);
        }
        CHECK(c > 0 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }

    /* The agent's own signal state is not the command's: started as 10.0-10.3's SystemStarter starts
     * it, with SIGINT ignored, ^C on the terminal and guest-exec-signal 2 still end the command; so
     * does SIGQUIT, though the agent blocks it. */
    {
        void (*was)() = (void (*)())signal(SIGINT, SIG_IGN);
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
        signal(SIGINT, (void (*)())was);
    }

    /* The modes a terminal session gets: what a host's terminal sends, whatever the system's
     * defaults (IRIX's intr is DEL). */
    {
        int master = -1, slave_fd = -1;
        char name[128];
        struct termios t;

        CHECK(qga_open_pty(&master, name, sizeof name) == 0);
        if (master >= 0)
            slave_fd = open(name, O_RDWR | O_NOCTTY);
        CHECK(slave_fd >= 0);
        if (slave_fd >= 0) {
            CHECK(qga_pty_modes(slave_fd) == 0);
            CHECK(tcgetattr(slave_fd, &t) == 0 && t.c_cc[VINTR] == 3 && t.c_cc[VERASE] == 0x7f &&
                  !(t.c_iflag & ISTRIP) && (t.c_cflag & CSIZE) == CS8);
            close(slave_fd);
        }
        CHECK(qga_pty_modes(-1) != 0);
        if (master >= 0)
            close(master);
    }

    /* What is not a session is told so. */
    CHECK(reply_is("{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":999999}}",
                   "{\"error\":{\"class\":\"GenericError\",\"desc\":\"PID 999999 does not exist\"}}\n"));
    sb_free(&out);
    sb_free(&err);
}

/* A request answered later (QGA_LATER): nothing at once, then the answer, with the id echoed;
 * qga_answer() with nothing pending does nothing. */
static int later_handler(const json *args, json **ret, char *err, size_t errlen)
{
    (void)args;
    (void)ret;
    (void)err;
    (void)errlen;
    return QGA_LATER;
}

static void test_later(void)
{
    static const char req1[] = "{\"execute\":\"x-selftest-later\",\"id\":7}";
    static const char req2[] = "{\"execute\":\"x-selftest-later\"}";
    static const char req3[] = "{\"execute\":\"x-selftest-later-quiet\",\"id\":8}";
    sbuf out;

    sb_init(&out);
    qga_register("x-selftest-later", later_handler);
    qga_handle(req1, strlen(req1), &out);
    CHECK(out.len == 0 && qga_pending());
    CHECK(!qga_take_answer(&out));
    qga_answer(NULL, NULL);
    CHECK(!qga_pending());
    CHECK(qga_take_answer(&out) && strcmp(sb_cstr(&out), "{\"return\":{},\"id\":7}\n") == 0);
    CHECK(!qga_take_answer(&out));
    sb_reset(&out);
    qga_handle(req2, strlen(req2), &out);
    qga_answer(NULL, "it went wrong");
    CHECK(qga_take_answer(&out) && strcmp(sb_cstr(&out),
          "{\"error\":{\"class\":\"GenericError\",\"desc\":\"it went wrong\"}}\n") == 0);
    qga_answer(json_obj(), NULL);                   /* nothing pending: dropped */
    CHECK(!qga_pending() && !qga_take_answer(&out));
    /* One that replies nothing on success (QGA_NOREPLY) does so later too, but for an error. */
    qga_register_ex("x-selftest-later-quiet", later_handler, QGA_NOREPLY);
    qga_handle(req3, strlen(req3), &out);
    qga_answer(json_obj(), NULL);
    CHECK(!qga_pending() && !qga_take_answer(&out));
    qga_handle(req3, strlen(req3), &out);
    qga_answer(NULL, "");
    CHECK(qga_take_answer(&out) && strstr(sb_cstr(&out), "command failed") != NULL);
    sb_free(&out);

    /* qga_setenv, IRIX's stand-in for setenv(3). */
    CHECK(qga_setenv("QGA_SELFTEST", "one", 1) == 0 && strcmp(getenv("QGA_SELFTEST"), "one") == 0);
    CHECK(qga_setenv("QGA_SELFTEST", "two", 0) == 0 && strcmp(getenv("QGA_SELFTEST"), "one") == 0);
    CHECK(qga_setenv("QGA_SELFTEST", "two", 1) == 0 && strcmp(getenv("QGA_SELFTEST"), "two") == 0);
}

#if defined(__sgi) || defined(AGENT_IRIX)   /* the guest, and the host tests (tests/agent) */
/* The reply to a request, waiting as serve.c does for one that is answered later (at most ~60 s). */
static json *call_waiting(const char *req, json **keep)
{
    sbuf out;
    const char *err;
    json *j, *r;
    int k;

    sb_init(&out);
    qga_handle(req, strlen(req), &out);
    for (k = 0; k < 600 && out.len == 0 && qga_pending(); k++) {
        fd_set rd, wr;
        struct timeval tv;
        int maxfd = -1;

        FD_ZERO(&rd);
        FD_ZERO(&wr);
        qga_poll_fill(&rd, &wr, &maxfd);
        tv.tv_sec = 0;
        tv.tv_usec = 100000;
        select(maxfd + 1, &rd, &wr, NULL, &tv);
        qga_poll_service();
        qga_take_answer(&out);
    }
    j = json_parse(out.p, out.len, &err);
    sb_free(&out);
    *keep = j;
    r = j ? json_obj_get(j, "return") : NULL;
    if (!r)
        printf("  request %s failed\n", req);
    return r;
}
#endif

#ifdef __sgi
/* guest-network-get-listeners: netstat's table, a socket at a time, beside the interfaces. A TCP
 * socket the test listens on itself is among them, with its address. */
static void test_listeners(void)
{
    json *keep, *r, *l;
    struct sockaddr_in sa;
    int s = socket(AF_INET, SOCK_STREAM, 0), port = 0, found = 0, sane = 1;
    size_t k;

    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (s >= 0 && bind(s, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(s, 1) == 0) {
        int len = sizeof sa;

        if (getsockname(s, (struct sockaddr *)&sa, &len) == 0)
            port = ntohs(sa.sin_port);
    }
    CHECK(port > 0);
    r = call_waiting("{\"execute\":\"guest-network-get-listeners\"}", &keep);
    CHECK(r != NULL);
    CHECK(!qga_pending());
    l = r ? json_obj_get(r, "listeners") : NULL;
    CHECK(l && l->type == J_ARR && l->n > 0);
    CHECK(r && json_obj_get(r, "interfaces") && json_obj_get(r, "interfaces")->type == J_ARR);
    for (k = 0; l && l->type == J_ARR && k < l->n; k++) {
        json *o = l->items[k], *pr = json_obj_get(o, "protocol"), *fa = json_obj_get(o, "family");
        json *ad = json_obj_get(o, "address"), *po = json_obj_get(o, "port");

        if (!pr || !fa || !ad || !po || po->type != J_INT || strcmp(fa->s, "ipv4") != 0 ||
            (strcmp(pr->s, "tcp") != 0 && strcmp(pr->s, "udp") != 0))
            sane = 0;
        else if (strcmp(pr->s, "tcp") == 0 && po->i == port && strcmp(ad->s, "127.0.0.1") == 0)
            found = 1;
    }
    CHECK(sane);
    CHECK(found);
    json_free(keep);
    if (s >= 0)
        close(s);
}
#endif

int qga_selftest(void)
{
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
    qga_listeners_register();
    test_later();
    test_file();
    test_exec();
    test_session();
#ifdef __sgi
    test_listeners();
#endif
    test_system();
    test_hw_freeze();
    test_logstream();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
