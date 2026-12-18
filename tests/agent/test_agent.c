/*
 * Host tests of an agent's portable code: built once against irix/ and once against macos/
 * (AGENT_IRIX, AGENT_MACOS), with the guest-only parts stood in for by guest_<agent>.c.
 *
 * The agent's own self-test (selftest.c, which `--self-test` runs in the guest) is included
 * here, and its checks of the JSON parser, base64, the dispatcher, the file and exec commands
 * and the log stream run as they are; its checks of the guest-only commands do not. What follows
 * it are the cases it leaves out: every parse error and escape, the dispatcher's failure paths
 * and argument helpers, the file and exec commands' errors and limits, and the ssh commands,
 * against a scratch home directory.
 *
 *   make -C tests
 */
#include "selftest.c"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

char qga_self_path[1024];

static char tmpdir[256];

/* -------- helpers -------- */

/* The reply to a request, as text, without its newline; static, valid until the next call. */
static const char *
reply(const char *req)
{
    static char buf[8192];
    sbuf out;

    sb_init(&out);
    qga_handle(req, strlen(req), &out);
    snprintf(buf, sizeof buf, "%s", sb_cstr(&out));
    if (strlen(buf) > 0 && buf[strlen(buf) - 1] == '\n')
        buf[strlen(buf) - 1] = '\0';
    sb_free(&out);
    return buf;
}

static int
starts_with(const char *s, const char *prefix)
{
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

/* The reply is an error whose desc contains want. */
static int
error_has(const char *req, const char *want)
{
    const char *r = reply(req);
    int ok = starts_with(r, "{\"error\":{\"class\":\"GenericError\",\"desc\":\"") && strstr(r, want) != NULL;

    if (!ok)
        printf("  req %s\n  got %s\n  want an error with %s\n", req, r, want);
    return ok;
}

static json *
parse(const char *s)
{
    const char *err = NULL;

    return json_parse(s, strlen(s), &err);
}

static int
parse_fails(const char *s, const char *want)
{
    const char *err = NULL;
    json *j = json_parse(s, strlen(s), &err);

    if (j != NULL || err == NULL || strstr(err, want) == NULL) {
        printf("  %s: got %s, want the error %s\n", s, j ? "a value" : err ? err : "(none)", want);
        json_free(j);
        return 0;
    }
    return 1;
}

static int
serializes(const json *j, const char *want)
{
    sbuf b;
    int ok;

    sb_init(&b);
    json_serialize(j, &b);
    ok = strcmp(sb_cstr(&b), want) == 0;
    if (!ok)
        printf("  serialized %s, want %s\n", sb_cstr(&b), want);
    sb_free(&b);
    return ok;
}

static qga_i64
int_member(const json *o, const char *key)
{
    const json *v = json_obj_get(o, key);

    return v && v->type == J_INT ? v->i : -999;
}

static void
write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");

    CHECK(f != NULL);
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static char *
read_file(const char *path)
{
    static char buf[4096];
    FILE *f = fopen(path, "r");
    size_t n;

    buf[0] = 0;
    if (!f)
        return NULL;
    n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    return buf;
}

/* -------- util -------- */

static void
test_util(void)
{
    char err[16], path[300], *s;
    sbuf b;
    int k;

    sb_init(&b);
    CHECK(strcmp(sb_cstr(&b), "") == 0);
    for (k = 0; k < 10000; k++)
        sb_putc(&b, 'a' + k % 26);
    CHECK(b.len == 10000 && b.p[9999] == 'a' + 9999 % 26);
    sb_reset(&b);
    CHECK(b.len == 0 && strcmp(sb_cstr(&b), "") == 0);
    sb_append(&b, "abc", 2);
    sb_puts(&b, "xyz");
    CHECK(strcmp(sb_cstr(&b), "abxyz") == 0);
    sb_free(&b);

    s = qga_xstrndup("hello", 3);
    CHECK(strcmp(s, "hel") == 0);
    free(s);
    s = qga_xstrdup("");
    CHECK(strcmp(s, "") == 0);
    free(s);
    s = (char *)qga_xmalloc(0);
    s = (char *)qga_xrealloc(s, 0);
    free(s);

    /* An error message is cut to its buffer, and the handler's return is 1. */
    CHECK(qga_seterr(err, sizeof err, "%s %d", "a long message", 12345) == 1);
    CHECK(strlen(err) == sizeof err - 1 && strncmp(err, "a long message", 14) == 0);

    /* Logs: two files at most; a third is refused, as is one that cannot be opened. */
    snprintf(path, sizeof path, "%s/no/such/dir/log", tmpdir);
    qga_log_open(path);
    snprintf(path, sizeof path, "%s/log1", tmpdir);
    qga_log_open(path);
    snprintf(path, sizeof path, "%s/log2", tmpdir);
    qga_log_open(path);
    snprintf(path, sizeof path, "%s/log3", tmpdir);
    qga_log_open(path);
    qga_log("hello %d", 42);
    snprintf(path, sizeof path, "%s/log1", tmpdir);
    s = read_file(path);
    CHECK(s && strstr(s, "qemu-guest-agent: hello 42\n") != NULL);
    snprintf(path, sizeof path, "%s/log2", tmpdir);
    s = read_file(path);
    CHECK(s && strstr(s, "qemu-guest-agent: hello 42\n") != NULL);
    snprintf(path, sizeof path, "%s/log3", tmpdir);
    s = read_file(path);
    CHECK(s == NULL || s[0] == 0);
#ifdef AGENT_IRIX
    /* While the filesystems are frozen nothing is written. */
    qga_log_pause(1);
    qga_log("while frozen");
    qga_log_pause(0);
    snprintf(path, sizeof path, "%s/log1", tmpdir);
    s = read_file(path);
    CHECK(s && strstr(s, "while frozen") == NULL);
#endif
}

/* -------- json -------- */

static void
test_json_more(void)
{
    json *j, *o;

    /* What the serializer escapes, and what it cannot represent. */
    j = json_str("\"\\\n\r\t\b\f\x01\x1f/\x7f");
    CHECK(serializes(j, "\"\\\"\\\\\\n\\r\\t\\b\\f\\u0001\\u001f/\x7f\""));
    json_free(j);
    j = json_real(strtod("nan", NULL));
    CHECK(serializes(j, "null"));
    j->d = strtod("-inf", NULL);
    CHECK(serializes(j, "null"));
    json_free(j);
    j = json_arr();
    json_arr_add(j, json_null());
    json_arr_add(j, json_bool(0));
    json_arr_add(j, json_int(-1));
    json_arr_add(j, json_strn("ab\0cd", 2));
    json_arr_add(j, json_obj());
    CHECK(serializes(j, "[null,false,-1,\"ab\",{}]"));
    CHECK(json_obj_get(j, "x") == NULL);    /* not an object */
    CHECK(json_obj_get(NULL, "x") == NULL);
    json_free(j);

    /* Escapes in, as UTF-8 out: two and three bytes, upper-case hex, every short escape. */
    j = parse("\"\\u00E9\\u20ac\\b\\f\\r\\/\"");
    CHECK(j && j->type == J_STR && strcmp(j->s, "\xc3\xa9\xe2\x82\xac\b\f\r/") == 0);
    json_free(j);

    CHECK(parse_fails("\"\\u12\"", "truncated"));
    CHECK(parse_fails("\"\\u12G4\"", "bad \\u escape"));
    CHECK(parse_fails("\"\\ud83d\\u0041\"", "bad surrogate pair"));
    CHECK(parse_fails("\"\\ud83dx\"", "lone surrogate"));
    CHECK(parse_fails("\"\\ud83d\\uzzzz\"", "bad \\u escape"));
    CHECK(parse_fails("\"\\udc00\"", "lone surrogate"));
    CHECK(parse_fails("\"\\q\"", "bad escape"));
    CHECK(parse_fails("\"a\x01\"", "control character"));
    CHECK(parse_fails("\"abc\\", "unterminated"));

    /* Numbers. */
    j = parse("1e5");
    CHECK(j && j->type == J_REAL && j->d == 100000.0);
    json_free(j);
    j = parse("-2.5E-2");
    CHECK(j && j->type == J_REAL && j->d == -0.025);
    json_free(j);
    j = parse("1e+2");
    CHECK(j && j->type == J_REAL && j->d == 100.0);
    json_free(j);
    j = parse("9223372036854775808");          /* one past the largest int64: a real */
    CHECK(j && j->type == J_REAL);
    json_free(j);
    j = parse("-0");
    CHECK(j && j->type == J_INT && j->i == 0);
    json_free(j);
    CHECK(parse_fails("-", "bad number"));
    CHECK(parse_fails("1e", "bad number"));
    CHECK(parse_fails("1e+", "bad number"));
    {
        char longnum[400];

        memset(longnum, '7', sizeof longnum - 1);
        longnum[sizeof longnum - 1] = 0;
        CHECK(parse_fails(longnum, "number too long"));
    }

    /* Arrays and objects cut short or malformed. */
    CHECK(parse_fails("[1", "unterminated array"));
    CHECK(parse_fails("[1 2]", "expected ',' or ']'"));
    CHECK(parse_fails("[1,", ""));
    CHECK(parse_fails("{1:2}", ""));
    CHECK(parse_fails("{\"a\\q\":1}", "bad escape"));
    CHECK(parse_fails("{\"a\"", "expected ':'"));
    CHECK(parse_fails("{\"a\":}", ""));
    CHECK(parse_fails("{\"a\":1", "unterminated object"));
    CHECK(parse_fails("{\"a\":1 \"b\":2}", "expected ',' or '}'"));
    CHECK(parse_fails("nul", ""));
    CHECK(parse_fails("@", ""));

    /* A key set twice keeps its place and takes the new value. */
    o = json_obj();
    json_obj_set(o, "a", json_int(1));
    json_obj_set(o, "b", json_int(2));
    json_obj_set(o, "a", json_str("x"));
    CHECK(serializes(o, "{\"a\":\"x\",\"b\":2}"));
    json_free(o);

    /* Whitespace of every kind around values. */
    j = parse(" \t\r\n{ \"k\" :\n[ true , false ] }\n ");
    CHECK(j && serializes(j, "{\"k\":[true,false]}"));
    json_free(j);
}

/* -------- the dispatcher -------- */

static int t_fail(const json *a, json **r, char *e, size_t n) { (void)a; (void)r; (void)e; (void)n; return 1; }

static int
t_fail_msg(const json *a, json **r, char *e, size_t n)
{
    (void)a;
    *r = json_int(1);               /* a failing handler's value is not leaked */
    return qga_seterr(e, n, "it broke");
}

static int t_quiet(const json *a, json **r, char *e, size_t n) { (void)a; (void)e; (void)n; *r = json_int(5); return 0; }

static int
t_args(const json *a, json **r, char *e, size_t n)
{
    qga_i64 i = 7, j = 0;
    const char *s = "dflt", *t = NULL;
    int b = -1;

    if (qga_opt_int(a, "i", &i, e, n) || qga_opt_str(a, "s", &s, e, n) ||
        qga_opt_bool(a, "b", &b, e, n) || qga_need_int(a, "j", &j, e, n) ||
        qga_need_str(a, "t", &t, e, n))
        return 1;
    *r = json_obj();
    json_obj_set(*r, "i", json_int(i + j));
    json_obj_set(*r, "s", json_str(s));
    json_obj_set(*r, "t", json_str(t));
    json_obj_set(*r, "b", json_int(b));
    return 0;
}

static void
test_dispatch_more(void)
{
    char req[512];
    json *keep, *r, *c;
    size_t k;
    int found;

    qga_register("t-fail", t_fail);
    qga_register("t-fail-msg", t_fail_msg);
    qga_register_ex("t-quiet", t_quiet, QGA_NOREPLY);
    qga_register_ex("t-quiet-fail", t_fail_msg, QGA_NOREPLY);
    qga_register_ex("t-blocked", t_quiet, QGA_BLOCK_FROZEN);
    qga_register("t-args", t_args);

    CHECK(strcmp(reply("{\"execute\":\"t-fail\"}"),
                 "{\"error\":{\"class\":\"GenericError\",\"desc\":\"command failed\"}}") == 0);
    CHECK(strcmp(reply("{\"execute\":\"t-fail-msg\",\"id\":1}"),
                 "{\"error\":{\"class\":\"GenericError\",\"desc\":\"it broke\"},\"id\":1}") == 0);
    /* success-response false: nothing at all on success, the error on failure. */
    CHECK(strcmp(reply("{\"execute\":\"t-quiet\"}"), "") == 0);
    CHECK(error_has("{\"execute\":\"t-quiet-fail\"}", "it broke"));
    /* An id of any kind comes back as it was. */
    CHECK(strcmp(reply("{\"execute\":\"guest-ping\",\"arguments\":null,\"id\":{\"a\":[1,\"x\"]}}"),
                 "{\"return\":{},\"id\":{\"a\":[1,\"x\"]}}") == 0);
    CHECK(error_has("{\"execute\":", "JSON parse error: "));
    CHECK(error_has("{\"execute\":7}", "Dictionary missing 'execute' key"));
    /* A command name too long for the message is cut, not overrun. */
    strcpy(req, "{\"execute\":\"");
    for (k = 0; k < 300; k++)
        strcat(req, "n");
    strcat(req, "\"}");
    CHECK(starts_with(reply(req), "{\"error\":{\"class\":\"CommandNotFound\",\"desc\":\"The command nnn"));

    /* Frozen: what is marked so is refused, the rest runs. */
    qga_frozen = 1;
    CHECK(error_has("{\"execute\":\"t-blocked\"}",
                    "Command t-blocked has been disabled: the command is not allowed while the filesystem is frozen"));
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/\"}}", "has been disabled"));
    CHECK(strcmp(reply("{\"execute\":\"t-fail-msg\"}"),
                 "{\"error\":{\"class\":\"GenericError\",\"desc\":\"it broke\"}}") == 0);
    qga_frozen = 0;
    CHECK(strcmp(reply("{\"execute\":\"t-blocked\"}"), "{\"return\":5}") == 0);

    /* The argument helpers: defaults, values, and each wrong type or missing one. */
    CHECK(strcmp(reply("{\"execute\":\"t-args\",\"arguments\":{\"j\":1,\"t\":\"u\"}}"),
                 "{\"return\":{\"i\":8,\"s\":\"dflt\",\"t\":\"u\",\"b\":-1}}") == 0);
    CHECK(strcmp(reply("{\"execute\":\"t-args\",\"arguments\":{\"i\":2,\"s\":\"v\",\"b\":true,\"j\":1,\"t\":\"u\"}}"),
                 "{\"return\":{\"i\":3,\"s\":\"v\",\"t\":\"u\",\"b\":1}}") == 0);
    CHECK(error_has("{\"execute\":\"t-args\"}", "Parameter 'j' is missing"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"j\":1}}", "Parameter 't' is missing"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"i\":\"2\"}}",
                    "Invalid parameter type for 'i', expected: integer"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"s\":2}}",
                    "Invalid parameter type for 's', expected: string"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"b\":1}}",
                    "Invalid parameter type for 'b', expected: boolean"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"j\":1.5}}",
                    "Invalid parameter type for 'j', expected: integer"));
    CHECK(error_has("{\"execute\":\"t-args\",\"arguments\":{\"j\":1,\"t\":null}}",
                    "Invalid parameter type for 't', expected: string"));

    /* guest-info says which commands answer nothing on success. */
    r = call("{\"execute\":\"guest-info\"}", &keep);
    CHECK(r != NULL);
    found = 0;
    c = r ? json_obj_get(r, "supported_commands") : NULL;
    for (k = 0; c && k < c->n; k++) {
        const json *e = c->items[k];

        CHECK(json_obj_get(e, "enabled")->b == 1);
        if (strcmp(json_obj_get(e, "name")->s, "t-quiet") == 0) {
            found++;
            CHECK(json_obj_get(e, "success-response")->b == 0);
        }
        if (strcmp(json_obj_get(e, "name")->s, "guest-ping") == 0) {
            found++;
            CHECK(json_obj_get(e, "success-response")->b == 1);
        }
    }
    CHECK(found == 2);
    CHECK(strcmp(json_obj_get(r, "version")->s, QGA_VERSION) == 0);
    json_free(keep);
    CHECK(qga_command_name(qga_ncommands()) == NULL);
    CHECK(!qga_command_noreply(qga_ncommands()));
}

/* Last: the table is full afterwards, and the excess is not registered. */
static void
test_dispatch_full(void)
{
    size_t k;

    for (k = 0; k < 200; k++)
        qga_register("t-filler", t_quiet);
    CHECK(qga_ncommands() == 128);
}

/* -------- file commands -------- */

static qga_i64
open_handle(const char *path, const char *mode)
{
    char req[600];
    json *keep, *r;
    qga_i64 h;

    if (mode)
        snprintf(req, sizeof req, "{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"%s\",\"mode\":\"%s\"}}",
                 path, mode);
    else
        snprintf(req, sizeof req, "{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"%s\"}}", path);
    r = call(req, &keep);
    h = r && r->type == J_INT ? r->i : -1;
    json_free(keep);
    return h;
}

static int
file_cmd(const char *cmd, qga_i64 h, const char *more, json **keep, json **ret)
{
    char req[1200];

    snprintf(req, sizeof req, "{\"execute\":\"guest-file-%s\",\"arguments\":{\"handle\":%lld%s%s}}",
             cmd, h, more ? "," : "", more ? more : "");
    *ret = call(req, keep);
    return *ret != NULL;
}

static void
test_file_more(void)
{
    char path[300], req[600], more[200];
    qga_i64 h, hs[64];
    json *keep, *r;
    int k;

    snprintf(path, sizeof path, "%s/file", tmpdir);

    /* Modes: w truncates, a appends, r is the default and reads only. */
    h = open_handle(path, "wb");
    CHECK(h >= 0);
    CHECK(file_cmd("write", h, "\"buf-b64\":\"aGVsbG8gd29ybGQ=\",\"count\":5", &keep, &r) &&
          int_member(r, "count") == 5 && json_obj_get(r, "eof")->b == 0);
    json_free(keep);
    CHECK(file_cmd("close", h, NULL, &keep, &r));
    json_free(keep);
    CHECK(strcmp(read_file(path), "hello") == 0);
    h = open_handle(path, "a");
    CHECK(file_cmd("write", h, "\"buf-b64\":\"IQ==\"", &keep, &r) && int_member(r, "count") == 1);
    json_free(keep);
    CHECK(file_cmd("close", h, NULL, &keep, &r));
    json_free(keep);
    CHECK(strcmp(read_file(path), "hello!") == 0);
    h = open_handle(path, NULL);
    CHECK(h >= 0);
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%lld,\"buf-b64\":\"IQ==\"}}", h), req),
                    "failed to write to file"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%lld,\"buf-b64\":\"!!\"}}", h), req),
                    "invalid base64 in 'buf-b64'"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":%lld}}", h), req),
                    "Parameter 'buf-b64' is missing"));
    /* Reads: the default count, a count of 0, and counts out of range. */
    CHECK(file_cmd("read", h, NULL, &keep, &r) && int_member(r, "count") == 6 &&
          strcmp(json_obj_get(r, "buf-b64")->s, "aGVsbG8h") == 0 && json_obj_get(r, "eof")->b == 1);
    json_free(keep);
    CHECK(file_cmd("read", h, "\"count\":0", &keep, &r) && int_member(r, "count") == 0);
    json_free(keep);
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-read\",\"arguments\":{\"handle\":%lld,\"count\":-1}}", h), req),
                    "value '-1' is invalid for argument count (0..65536)"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-read\",\"arguments\":{\"handle\":%lld,\"count\":65537}}", h), req),
                    "is invalid for argument count"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-read\",\"arguments\":{\"handle\":%lld,\"count\":\"1\"}}", h), req),
                    "expected: integer"));

    /* Seeks by number and by name, from each end. */
    CHECK(file_cmd("seek", h, "\"offset\":-2,\"whence\":\"end\"", &keep, &r) && int_member(r, "position") == 4);
    json_free(keep);
    CHECK(file_cmd("seek", h, "\"offset\":-1,\"whence\":\"cur\"", &keep, &r) && int_member(r, "position") == 3);
    json_free(keep);
    CHECK(file_cmd("seek", h, "\"offset\":1,\"whence\":\"set\"", &keep, &r) && int_member(r, "position") == 1);
    json_free(keep);
    CHECK(file_cmd("seek", h, "\"offset\":1,\"whence\":1", &keep, &r) && int_member(r, "position") == 2);
    json_free(keep);
    CHECK(file_cmd("read", h, "\"count\":2", &keep, &r) && strcmp(json_obj_get(r, "buf-b64")->s, "bGw=") == 0 &&
          json_obj_get(r, "eof")->b == 0);
    json_free(keep);
    snprintf(more, sizeof more, "\"offset\":0");
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,%s}}", h, more), req),
                    "Parameter 'whence' is missing"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,\"offset\":0,\"whence\":\"middle\"}}", h), req),
                    "invalid whence"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,\"offset\":0,\"whence\":3}}", h), req),
                    "invalid whence"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,\"offset\":-100,\"whence\":0}}", h), req),
                    "failed to seek"));
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":%lld,\"whence\":0}}", h), req),
                    "Parameter 'offset' is missing"));
    CHECK(file_cmd("close", h, NULL, &keep, &r));
    json_free(keep);
    /* Closed is gone. */
    CHECK(error_has((snprintf(req, sizeof req,
                    "{\"execute\":\"guest-file-close\",\"arguments\":{\"handle\":%lld}}", h), req),
                    "has not been found"));
    CHECK(error_has("{\"execute\":\"guest-file-flush\",\"arguments\":{\"handle\":-5}}", "has not been found"));
    CHECK(error_has("{\"execute\":\"guest-file-seek\",\"arguments\":{\"handle\":-5,\"offset\":0,\"whence\":0}}",
                    "has not been found"));
    CHECK(error_has("{\"execute\":\"guest-file-write\",\"arguments\":{\"handle\":-5,\"buf-b64\":\"\"}}",
                    "has not been found"));
    CHECK(error_has("{\"execute\":\"guest-file-read\",\"arguments\":{}}", "Parameter 'handle' is missing"));

    /* Opening: bad modes, a missing file, a missing path. */
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/tmp\",\"mode\":\"x\"}}",
                    "invalid file open mode 'x'"));
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/tmp\",\"mode\":\"rw\"}}",
                    "invalid file open mode 'rw'"));
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/nonexistent/f\",\"mode\":\"r+\"}}",
                    "Failed to open file '/nonexistent/f' (mode: 'r+')"));
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"mode\":\"r\"}}", "Parameter 'path' is missing"));
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/tmp\",\"mode\":1}}",
                    "expected: string"));

    /* Not a regular file: the end is a read of nothing, and fsync's refusal is no error. */
    h = open_handle("/dev/null", "r+");
    CHECK(h >= 0);
    CHECK(file_cmd("read", h, "\"count\":10", &keep, &r) && int_member(r, "count") == 0 &&
          json_obj_get(r, "eof")->b == 1);
    json_free(keep);
    CHECK(file_cmd("flush", h, NULL, &keep, &r));
    json_free(keep);
    CHECK(file_cmd("close", h, NULL, &keep, &r));
    json_free(keep);

    /* 64 handles at most. */
    for (k = 0; k < 64; k++) {
        hs[k] = open_handle("/dev/null", "r");
        CHECK(hs[k] >= 0);
    }
    CHECK(error_has("{\"execute\":\"guest-file-open\",\"arguments\":{\"path\":\"/dev/null\"}}", "too many open files"));
    for (k = 0; k < 64; k++) {
        CHECK(file_cmd("close", hs[k], NULL, &keep, &r));
        json_free(keep);
    }
    snprintf(path, sizeof path, "%s/file", tmpdir);
    unlink(path);
}

/* -------- exec -------- */

/* Polls guest-exec-status until the process has exited; its status, or NULL. */
static json *
wait_exec(qga_i64 pid, json **keep)
{
    char req[128];
    int k;
    json *r;

    for (k = 0; k < 500; k++) {
        fd_set rs, ws;
        struct timeval tv;
        int maxfd = -1;

        /* What the serve loop does: wait on the children's pipes, then service them. */
        FD_ZERO(&rs);
        FD_ZERO(&ws);
        qga_poll_fill(&rs, &ws, &maxfd);
        tv.tv_sec = 0;
        tv.tv_usec = 20000;
        select(maxfd + 1, &rs, &ws, NULL, &tv);
        qga_poll_service();
        snprintf(req, sizeof req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
        r = call(req, keep);
        if (r == NULL)
            return NULL;
        if (json_obj_get(r, "exited")->b)
            return r;
        json_free(*keep);
    }
    *keep = NULL;
    return NULL;
}

static qga_i64
start(const char *req)
{
    json *keep, *r = call(req, &keep);
    qga_i64 pid = r ? int_member(r, "pid") : -1;

    json_free(keep);
    return pid;
}

static void
test_exec_more(void)
{
    char *req, *big;
    sbuf in, dec;
    qga_i64 pid, pids[64];
    json *keep, *r;
    size_t k;

    /* Arguments that are not what they must be. */
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{}}", "Parameter 'path' is missing"));
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":\"-c\"}}",
                    "expected: array of string"));
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[1]}}",
                    "expected: array of string"));
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"env\":{}}}",
                    "Invalid parameter type for 'env'"));
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"input-data\":\"*\"}}",
                    "invalid base64 in 'input-data'"));
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"capture-output\":1}}",
                    "expected: boolean"));
    CHECK(error_has("{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":999999999}}",
                    "PID 999999999 does not exist"));
    CHECK(error_has("{\"execute\":\"guest-exec-status\",\"arguments\":{}}", "Parameter 'pid' is missing"));

    /* The environment is the one given, and nothing else. */
    pid = start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\","
                "\"arg\":[\"-c\",\"echo \\\"$FOO:$HOME\\\"\"],\"env\":[\"FOO=bar\"],\"capture-output\":true}}");
    r = wait_exec(pid, &keep);
    CHECK(r && int_member(r, "exitcode") == 0);
    if (r) {
        sb_init(&dec);
        CHECK(base64_decode(json_obj_get(r, "out-data")->s, strlen(json_obj_get(r, "out-data")->s), &dec) == 0 &&
              dec.len == 5 && memcmp(dec.p, "bar:\n", 5) == 0);
        sb_free(&dec);
        /* Once its status is told, the process is forgotten. */
        CHECK(json_obj_get(r, "out-truncated")->b == 0);
    }
    json_free(keep);

    /* Without capture-output there is no output in the status. */
    pid = start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"echo x\"]}}");
    r = wait_exec(pid, &keep);
    CHECK(r && int_member(r, "exitcode") == 0 && json_obj_get(r, "out-data") == NULL);
    json_free(keep);

    /* More input than a pipe holds, through cat and back: fed and drained as the child goes. */
    sb_init(&in);
    big = (char *)qga_xmalloc(300000);
    for (k = 0; k < 300000; k++)
        big[k] = (char)('a' + k % 23);
    base64_encode((const unsigned char *)big, 300000, &in);
    req = (char *)qga_xmalloc(in.len + 200);
    sprintf(req, "{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/cat\",\"input-data\":\"%s\","
                 "\"capture-output\":true}}", sb_cstr(&in));
    pid = start(req);
    r = wait_exec(pid, &keep);
    CHECK(r && int_member(r, "exitcode") == 0);
    if (r) {
        sb_init(&dec);
        CHECK(base64_decode(json_obj_get(r, "out-data")->s, strlen(json_obj_get(r, "out-data")->s), &dec) == 0 &&
              dec.len == 300000 && memcmp(dec.p, big, 300000) == 0);
        sb_free(&dec);
    }
    json_free(keep);

    /* A child that never reads its input: the agent stops feeding it, and does not die of it. */
    sprintf(req, "{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"exec 0<&-; sleep 0\"],"
                 "\"input-data\":\"%s\"}}", sb_cstr(&in));
    pid = start(req);
    r = wait_exec(pid, &keep);
    CHECK(r && int_member(r, "exitcode") == 0);
    json_free(keep);
    free(req);
    free(big);
    sb_free(&in);

    /* Output past 1 MiB is cut there, and the cut is said. */
    pid = start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\","
                "\"arg\":[\"-c\",\"dd if=/dev/zero bs=4096 count=300 2>/dev/null; echo e >&2\"],\"capture-output\":true}}");
    r = wait_exec(pid, &keep);
    CHECK(r && json_obj_get(r, "out-truncated")->b == 1 && json_obj_get(r, "err-truncated")->b == 0);
    if (r) {
        sb_init(&dec);
        CHECK(base64_decode(json_obj_get(r, "out-data")->s, strlen(json_obj_get(r, "out-data")->s), &dec) == 0 &&
              dec.len == 1024 * 1024);
        sb_free(&dec);
    }
    json_free(keep);

    /* 64 processes not yet reaped at most. */
    for (k = 0; k < 64; k++) {
        pids[k] = start("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"exit 4\"]}}");
        CHECK(pids[k] > 0);
    }
    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/true\"}}",
                    "too many unreaped guest-exec processes"));
    for (k = 0; k < 64; k++) {
        r = wait_exec(pids[k], &keep);
        CHECK(r && int_member(r, "exitcode") == 4);
        json_free(keep);
    }
}

/* -------- ssh -------- */

static struct passwd tester;
static char tester_home[1000];

/* The test's own passwd lookup: the ssh commands edit a scratch home, never a real user's. */
struct passwd *
getpwnam(const char *name)
{
    if (strcmp(name, "tester") != 0)
        return NULL;
    memset(&tester, 0, sizeof tester);
    tester.pw_name = "tester";
    tester.pw_dir = tester_home;
    tester.pw_uid = getuid();
    tester.pw_gid = getgid();
    return &tester;
}

static int
keys_are(const char *want)
{
    const char *r = reply("{\"execute\":\"guest-ssh-get-authorized-keys\",\"arguments\":{\"username\":\"tester\"}}");
    char exp[1024];

    snprintf(exp, sizeof exp, "{\"return\":{\"keys\":%s}}", want);
    if (strcmp(r, exp) != 0) {
        printf("  keys: got %s\n  want %s\n", r, exp);
        return 0;
    }
    return 1;
}

static void
test_ssh(void)
{
    char path[1200];
    struct stat st;
    const char *add = "{\"execute\":\"guest-ssh-add-authorized-keys\",\"arguments\":{\"username\":\"tester\",";
    const char *rm = "{\"execute\":\"guest-ssh-remove-authorized-keys\",\"arguments\":{\"username\":\"tester\",";
    char req[1200];

    snprintf(tester_home, sizeof tester_home, "%s/home", tmpdir);
    mkdir(tester_home, 0755);

    /* No file is no keys. */
    CHECK(keys_are("[]"));

    /* Added once each, in order, to a file only the user can read, in a directory likewise. */
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-ed25519 AAAA a@b\",\"ssh-rsa BBBB c@d\",\"ssh-ed25519 AAAA a@b\"]}}", add);
    CHECK(strcmp(reply(req), "{\"return\":{}}") == 0);
    CHECK(keys_are("[\"ssh-ed25519 AAAA a@b\",\"ssh-rsa BBBB c@d\"]"));
    snprintf(path, sizeof path, "%s/.ssh/authorized_keys", tester_home);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    snprintf(path, sizeof path, "%s/.ssh", tester_home);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0700);
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa BBBB c@d\",\"ecdsa CCCC e@f\"]}}", add);
    CHECK(strcmp(reply(req), "{\"return\":{}}") == 0);
    CHECK(keys_are("[\"ssh-ed25519 AAAA a@b\",\"ssh-rsa BBBB c@d\",\"ecdsa CCCC e@f\"]"));

    /* What the user wrote by hand: comments, blank lines, indentation and CRLF are read past. */
    snprintf(path, sizeof path, "%s/.ssh/authorized_keys", tester_home);
    write_file(path, "# mine\n\n   ssh-rsa DDDD g@h  \r\n\t# indented comment\nssh-ed25519 EEEE i@j");
    CHECK(keys_are("[\"ssh-rsa DDDD g@h\",\"ssh-ed25519 EEEE i@j\"]"));

    /* Removing: the keys named go, a key that is not there changes nothing. */
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa DDDD g@h\"]}}", rm);
    CHECK(strcmp(reply(req), "{\"return\":{}}") == 0);
    CHECK(strcmp(read_file(path), "ssh-ed25519 EEEE i@j\n") == 0);
    write_file(path, "ssh-ed25519 EEEE i@j\n# kept as it is\n");
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa ZZZZ none\"]}}", rm);
    CHECK(strcmp(reply(req), "{\"return\":{}}") == 0);
    CHECK(strcmp(read_file(path), "ssh-ed25519 EEEE i@j\n# kept as it is\n") == 0);

    /* reset replaces what is there. */
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa NEW n@n\"],\"reset\":true}}", add);
    CHECK(strcmp(reply(req), "{\"return\":{}}") == 0);
    CHECK(keys_are("[\"ssh-rsa NEW n@n\"]"));

    /* What is refused. */
    CHECK(error_has("{\"execute\":\"guest-ssh-get-authorized-keys\",\"arguments\":{}}", "Parameter 'username' is missing"));
    CHECK(error_has("{\"execute\":\"guest-ssh-get-authorized-keys\",\"arguments\":{\"username\":\"nobody-here\"}}",
                    "failed to get passwd entry for user 'nobody-here'"));
    snprintf(req, sizeof req, "%s\"reset\":true}}", add);
    CHECK(error_has(req, "Parameter 'keys' is missing"));
    snprintf(req, sizeof req, "%s\"keys\":\"ssh-rsa X\"}}", add);
    CHECK(error_has(req, "expected: array of string"));
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa X\",3]}}", rm);
    CHECK(error_has(req, "expected: array of string"));
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa X\\nssh-rsa Y\"]}}", add);
    CHECK(error_has(req, "keys must be single non-empty lines"));
    snprintf(req, sizeof req, "%s\"keys\":[\"\"]}}", add);
    CHECK(error_has(req, "keys must be single non-empty lines"));
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa X\"],\"reset\":\"yes\"}}", add);
    CHECK(error_has(req, "expected: boolean"));
    CHECK(keys_are("[\"ssh-rsa NEW n@n\"]"));

    /* A home whose .ssh is not a directory cannot take keys; the error says where. */
    snprintf(path, sizeof path, "%s/.ssh/authorized_keys", tester_home);
    unlink(path);
    snprintf(path, sizeof path, "%s/.ssh", tester_home);
    rmdir(path);
    write_file(path, "not a directory");
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa X\"]}}", add);
    CHECK(error_has(req, "failed to open"));
    snprintf(req, sizeof req, "%s\"keys\":[\"ssh-rsa X\"],\"reset\":true}}", add);
    CHECK(error_has(req, "failed to create"));
    CHECK(error_has("{\"execute\":\"guest-ssh-get-authorized-keys\",\"arguments\":{\"username\":\"tester\"}}",
                    "failed to open"));
    unlink(path);

    /* A home too long for the path buffers. */
    memset(tester_home, 'h', 950);
    tester_home[0] = '/';
    tester_home[950] = 0;
    CHECK(error_has("{\"execute\":\"guest-ssh-get-authorized-keys\",\"arguments\":{\"username\":\"tester\"}}",
                    "home directory path too long"));
    snprintf(tester_home, sizeof tester_home, "%s/home", tmpdir);
    rmdir(tester_home);
}

#ifdef AGENT_MACOS
/* -------- netstat (Mac OS X) -------- */

static void
test_netstat_more(void)
{
    char *a_inet[] = { "-an", "-f", "inet" }, *a_inet6[] = { "-an", "-f", "inet6" };
    char *a_route[] = { "-rn", "-f", "inet" }, *a_x[] = { "-an", "-x", "inet" };
    char *a_other[] = { "-an", "-f", "unix" }, *a_short[] = { "-an" };

    CHECK(qga_netstat_args_match(3, a_inet));
    CHECK(qga_netstat_args_match(3, a_inet6));
    CHECK(!qga_netstat_args_match(3, a_route));
    CHECK(!qga_netstat_args_match(3, a_x));
    CHECK(!qga_netstat_args_match(3, a_other));
    CHECK(!qga_netstat_args_match(1, a_short));
    /* A host build has no native table: the real netstat is always the one asked. */
    CHECK(!qga_netstat_native());
}
#endif

/* -------- sessions: what is refused -------- */

static void
test_session_more(void)
{
    char req[256];
    qga_i64 pid;
    json *keep, *r;

    CHECK(error_has("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/true\",\"tty\":true,\"rows\":70000}}",
                    "rows and cols must be between 0 and 65535"));
    /* A plain guest-exec is no session. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"exit 0\"]}}", &keep);
    pid = r ? json_obj_get(r, "pid")->i : -1;
    json_free(keep);
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":%lld}}", pid);
    CHECK(error_has(req, "is not a session"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld}}", pid);
    CHECK(error_has(req, "is not a session"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-resize\",\"arguments\":{\"pid\":%lld,\"rows\":1,\"cols\":1}}", pid);
    CHECK(error_has(req, "is not a session"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":1}}", pid);
    CHECK(error_has(req, "is not a session"));
    while (pid > 0) {                       /* reaped and forgotten */
        snprintf(req, sizeof req, "{\"execute\":\"guest-exec-status\",\"arguments\":{\"pid\":%lld}}", pid);
        r = call(req, &keep);
        if (!r || json_obj_get(r, "exited")->b)
            pid = 0;
        json_free(keep);
        if (pid)
            usleep(20000);
    }
    CHECK(error_has("{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":999999}}", "does not exist"));
    CHECK(error_has("{\"execute\":\"guest-exec-read\",\"arguments\":{}}", "Parameter 'pid' is missing"));

    /* Output the host does not read is held back, not lost: past 256 KiB the command waits. A read
     * takes at most max-bytes. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\","
             "\"head -c 300000 /dev/zero; echo done\"],\"stream\":true}}", &keep);
    pid = r ? json_obj_get(r, "pid")->i : -1;
    json_free(keep);
    CHECK(pid > 0);
    if (pid > 0) {
        sbuf out;
        int code, k;

        for (k = 0; k < 40; k++) {
            qga_poll_service();
            usleep(25000);
        }
        snprintf(req, sizeof req, "{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":%lld,\"max-bytes\":1}}", pid);
        r = call(req, &keep);
        CHECK(r && strcmp(json_obj_get(r, "out-data")->s, "AA==") == 0 && !json_obj_get(r, "exited")->b);
        json_free(keep);
        sb_init(&out);
        CHECK(session_until(pid, NULL, &out, NULL, &code) && code == 0);
        CHECK(out.len == 300000 - 1 + 5);
        sb_free(&out);
    }

    /* stdin the command does not read: past 256 KiB unwritten, guest-exec-input refuses. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sleep\",\"arg\":[\"30\"],\"stdin\":true}}", &keep);
    pid = r ? json_obj_get(r, "pid")->i : -1;
    json_free(keep);
    CHECK(pid > 0);
    if (pid > 0) {
        size_t n = 200 * 1024 / 3 * 4, at;
        char *big = (char *)malloc(n + 200);
        sbuf out;
        int code;

        at = (size_t)sprintf(big, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld,\"input-data\":\"", pid);
        memset(big + at, 'A', n);
        strcpy(big + at + n, "\"}}");
        r = call(big, &keep);
        CHECK(r && json_obj_get(r, "stdin-pending")->i > 0);
        json_free(keep);
        CHECK(error_has(big, "bytes behind; send less, later"));
        free(big);
        snprintf(req, sizeof req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":9}}", pid);
        r = call(req, &keep);
        json_free(keep);
        sb_init(&out);
        CHECK(session_until(pid, NULL, &out, NULL, &code) && code == 128 + 9);
        sb_free(&out);
    }

    /* A pipe session, without stdin and without a terminal: what each of those refuses. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sh\",\"arg\":[\"-c\",\"cat\"],\"stdin\":true}}", &keep);
    pid = r ? json_obj_get(r, "pid")->i : -1;
    json_free(keep);
    CHECK(pid > 0);
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-read\",\"arguments\":{\"pid\":%lld,\"max-bytes\":0}}", pid);
    CHECK(error_has(req, "max-bytes must be between 1 and"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld,\"input-data\":\"!!\"}}", pid);
    CHECK(error_has(req, "invalid base64 in 'input-data'"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-resize\",\"arguments\":{\"pid\":%lld,\"rows\":24,\"cols\":80}}", pid);
    CHECK(error_has(req, "has no terminal"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":99}}", pid);
    CHECK(error_has(req, "is not one"));
    /* Its end, twice: the second time stdin is already closed. */
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld,\"eof\":true}}", pid);
    r = call(req, &keep);
    CHECK(r != NULL);
    json_free(keep);
    r = call(req, &keep);
    CHECK(r && json_obj_get(r, "closed") && json_obj_get(r, "closed")->b);
    json_free(keep);
    {
        sbuf out;
        int code;

        sb_init(&out);
        CHECK(session_until(pid, NULL, &out, NULL, &code) && code == 0);
        sb_free(&out);
    }

    /* A session that is not stdin's: input refused. And one of a terminal, resized outside the
     * range, then killed. */
    r = call("{\"execute\":\"guest-exec\",\"arguments\":{\"path\":\"/bin/sleep\",\"arg\":[\"30\"],\"tty\":true}}", &keep);
    pid = r ? json_obj_get(r, "pid")->i : -1;
    json_free(keep);
    CHECK(pid > 0);
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-input\",\"arguments\":{\"pid\":%lld,\"input-data\":\"\"}}", pid);
    CHECK(error_has(req, "was not started with \\\"stdin\\\""));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-resize\",\"arguments\":{\"pid\":%lld,\"rows\":0,\"cols\":80}}", pid);
    CHECK(error_has(req, "rows and cols must be between 1 and 65535"));
    snprintf(req, sizeof req, "{\"execute\":\"guest-exec-signal\",\"arguments\":{\"pid\":%lld,\"signal\":9}}", pid);
    r = call(req, &keep);
    CHECK(r != NULL);
    json_free(keep);
    {
        sbuf out;
        int code;

        sb_init(&out);
        CHECK(session_until(pid, NULL, &out, NULL, &code) && code == 128 + 9);
        sb_free(&out);
    }
}

#ifdef AGENT_IRIX
extern int guest_interfaces_fail;

/* -------- guest-network-get-listeners (IRIX), from a netstat that prints IRIX's table -------- */

/* Writes text to path, mode 0755: 0, or -1. */
static int
write_script(const char *path, const char *text)
{
    FILE *fp = fopen(path, "w");

    if (!fp)
        return -1;
    fputs(text, fp);
    if (fclose(fp) != 0)
        return -1;
    return chmod(path, 0755);
}

static void
test_listeners_host(void)
{
    static const char table[] =
        "Active Internet connections (including servers)\n"
        "Proto Recv-Q Send-Q  Local Address          Foreign Address        (state)\n"
        "tcp        0      0  192.168.0.2.23         192.168.0.1.49158      ESTABLISHED\n"
        "tcp        0      0  *.23                   *.*                    LISTEN\n"
        "tcp        0      0  127.0.0.1.5432         *.*                    LISTEN\n"
        "tcp        0      0  *.0                    *.*                    CLOSED\n"
        "udp        0      0  *.111                  *.*                   \n"
        "udp        0      0  127.0.0.1.1033         10.0.0.1.53           \n"
        "udp        0      0  nonsense                *.*\n"
        "tcp        0      0  *.99999                *.*                    LISTEN\n";
    char script[300], fake[300], failing[300], missing[300], text[400];
    json *keep, *r, *l;

    snprintf(script, sizeof script, "%s/table", tmpdir);
    snprintf(fake, sizeof fake, "%s/netstat", tmpdir);
    snprintf(failing, sizeof failing, "%s/netstat-fails", tmpdir);
    snprintf(missing, sizeof missing, "%s/no-netstat", tmpdir);
    snprintf(text, sizeof text, "#!/bin/sh\n[ \"$*\" = \"-an -f inet\" ] || exit 2\nexec cat '%s'\n", script);
    CHECK(write_script(script, table) == 0);
    CHECK(write_script(fake, text) == 0);
    CHECK(write_script(failing, "#!/bin/sh\necho broken\nexit 1\n") == 0);

    qga_listeners_netstat = fake;
    r = call_waiting("{\"execute\":\"guest-network-get-listeners\",\"id\":\"L\"}", &keep);
    l = r ? json_obj_get(r, "listeners") : NULL;
    CHECK(l != NULL);
    if (l) {
        static const char want[] =
            "[{\"protocol\":\"tcp\",\"family\":\"ipv4\",\"address\":\"*\",\"port\":23},"
            "{\"protocol\":\"tcp\",\"family\":\"ipv4\",\"address\":\"127.0.0.1\",\"port\":5432},"
            "{\"protocol\":\"udp\",\"family\":\"ipv4\",\"address\":\"*\",\"port\":111}]";
        sbuf b;

        sb_init(&b);
        json_serialize(l, &b);
        CHECK(strcmp(sb_cstr(&b), want) == 0);
        if (strcmp(sb_cstr(&b), want) != 0)
            printf("  listeners: %s\n", sb_cstr(&b));
        sb_free(&b);
    }
    CHECK(r && json_obj_get(r, "interfaces") && json_obj_get(r, "interfaces")->type == J_ARR);
    CHECK(keep && json_obj_get(keep, "id") && strcmp(json_obj_get(keep, "id")->s, "L") == 0);
    json_free(keep);

    qga_listeners_netstat = failing;
    CHECK(call_waiting("{\"execute\":\"guest-network-get-listeners\"}", &keep) == NULL);
    CHECK(keep && strstr(json_obj_get(json_obj_get(keep, "error"), "desc")->s, "failed (status 0x100)") != NULL);
    json_free(keep);

    qga_listeners_netstat = missing;
    CHECK(call_waiting("{\"execute\":\"guest-network-get-listeners\"}", &keep) == NULL);
    CHECK(!qga_pending());
    json_free(keep);

    /* The interfaces fail: so does the request. */
    qga_listeners_netstat = fake;
    guest_interfaces_fail = 1;
    CHECK(call_waiting("{\"execute\":\"guest-network-get-listeners\"}", &keep) == NULL);
    CHECK(keep && strstr(json_obj_get(json_obj_get(keep, "error"), "desc")->s, "no interfaces here") != NULL);
    json_free(keep);

    /* A netstat that does not end is killed, and the request fails. */
    CHECK(write_script(failing, "#!/bin/sh\nexec sleep 30\n") == 0);
    qga_listeners_netstat = failing;
    qga_listeners_timeout = 1;
    CHECK(call_waiting("{\"execute\":\"guest-network-get-listeners\"}", &keep) == NULL);
    CHECK(keep && strstr(json_obj_get(json_obj_get(keep, "error"), "desc")->s, "did not finish in time") != NULL);
    json_free(keep);
    qga_listeners_timeout = 30;
    qga_listeners_netstat = "/usr/etc/netstat";
}
#endif

int
main(void)
{
    const char *base = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";

    signal(SIGPIPE, SIG_IGN);           /* as the agent's main() does */
    snprintf(tmpdir, sizeof tmpdir, "%s/qga-host-test.XXXXXX", base);
    if (mkdtemp(tmpdir) == NULL) {
        perror("mkdtemp");
        return 1;
    }

    /* The agent's own self-test, but for what only a guest has. */
    test_json();
    test_base64();
    test_dispatch();
    qga_file_register();
    qga_exec_register();
    qga_ssh_register();
#ifdef AGENT_MACOS
    qga_netstat_register();
    test_netstat_rewrite();
    test_netstat_more();
#endif
#ifdef AGENT_IRIX
    qga_listeners_register();
    test_later();
#endif
    test_file();
    test_exec();
    test_session();
    test_logstream();

    /* What it leaves out. */
    test_json_more();
    test_dispatch_more();
    test_file_more();
    test_exec_more();
    test_session_more();
#ifdef AGENT_IRIX
    test_listeners_host();
#endif
    test_ssh();
    test_util();
    test_dispatch_full();

    {
        char cmd[400];

        snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmpdir);
        if (system(cmd) != 0)
            printf("could not remove %s\n", tmpdir);
    }
    printf("test_agent: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
