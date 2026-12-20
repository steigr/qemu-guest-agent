#include "base64.h"
#include "dispatch.h"

#include <string.h>

#define MAX_COMMANDS 128

typedef struct {
    const char *name;
    qga_handler fn;
    int flags;
} cmd;

static cmd table[MAX_COMMANDS];
static size_t ncmds = 0;
static int delimit_next = 0;
int qga_frozen = 0;

void qga_register_ex(const char *name, qga_handler fn, int flags)
{
    if (ncmds < MAX_COMMANDS) {
        table[ncmds].name = name;
        table[ncmds].fn = fn;
        table[ncmds].flags = flags;
        ncmds++;
    }
}

void qga_register(const char *name, qga_handler fn)
{
    qga_register_ex(name, fn, 0);
}

int qga_command_noreply(size_t i)
{
    return i < ncmds && (table[i].flags & QGA_NOREPLY);
}

size_t qga_ncommands(void) { return ncmds; }

const char *qga_command_name(size_t i)
{
    return i < ncmds ? table[i].name : NULL;
}

void qga_request_delimiter(void) { delimit_next = 1; }

static json *error_obj(const char *klass, const char *desc)
{
    json *e = json_obj();
    json *o = json_obj();

    json_obj_set(e, "class", json_str(klass));
    json_obj_set(e, "desc", json_str(desc));
    json_obj_set(o, "error", e);
    return o;
}

/* What guest-request-part has brought of a request so far. A refused part drops it: dompteur sends
 * AIX's parts once and gives up on a refusal. */
static sbuf partial;
static int partial_open = 0;
static int partial_checked = 0;     /* a part of the request so far carried "crc32" */

static void emit(json *resp, sbuf *out);

/* A part's "crc32" (dispatch.h's QGA_PART_CHECKSUMS) against dec, what its "data" decoded to: 0 when
 * the part may be taken, else 1 with err set. *has is set when the part carries one. Once a part of a
 * request has had one, every later part of it must, so that a run of bytes lost from a part cannot
 * take its checksum with it. */
static int part_checksum(const json *args, const sbuf *dec, int *has, char *err, size_t errlen)
{
    const json *v = args ? json_obj_get(args, "crc32") : NULL;
    unsigned long sum;

    *has = 0;
    if (!v) {
        if (partial_checked)
            return qga_seterr(err, errlen, "%s missing: an earlier part of the request had a crc32",
                              QGA_PART_CHECKSUM_ERR);
        return 0;
    }
    if (v->type != J_INT || v->i < 0 || v->i > (qga_i64)0xFFFFFFFFUL)
        return qga_seterr(err, errlen, "%s invalid: 'crc32' must be an integer from 0 to 4294967295",
                          QGA_PART_CHECKSUM_ERR);
    sum = qga_crc32((const unsigned char *)dec->p, dec->len);
    if ((qga_i64)sum != v->i)
        return qga_seterr(err, errlen, "%s mismatch: 'data' has crc32 %lu, the part says %lu",
                          QGA_PART_CHECKSUM_ERR, sum, (unsigned long)v->i);
    *has = 1;
    return 0;
}

/* A part of a request (dispatch.h's QGA_REQUEST_PART). Returns 1 and has answered when the request
 * was one; the last part is answered with the whole request's reply. */
static int request_part(const json *args, sbuf *out)
{
    const json *data = args ? json_obj_get(args, "data") : NULL;
    const json *first = args ? json_obj_get(args, "first") : NULL;
    const json *last = args ? json_obj_get(args, "last") : NULL;
    sbuf whole, dec;
    char err[160];
    int has = 0;

    if (!partial_open) {
        sb_init(&partial);
        partial_open = 1;
    }
    if (!data || data->type != J_STR) {
        emit(error_obj("GenericError", data ? "Invalid parameter type for 'data', expected: string"
                                            : "Parameter 'data' is missing"), out);
        return 1;
    }
    if ((first && first->type != J_BOOL) || (last && last->type != J_BOOL)) {
        emit(error_obj("GenericError", "'first' and 'last' must be booleans"), out);
        return 1;
    }
    if (first && first->b) {
        sb_reset(&partial);
        partial_checked = 0;
    }
    sb_init(&dec);
    if (base64_decode(data->s, strlen(data->s), &dec) != 0) {
        sb_free(&dec);
        sb_reset(&partial);
        partial_checked = 0;
        emit(error_obj("GenericError", "Failed to decode base64 data in 'data'"), out);
        return 1;
    }
    err[0] = '\0';
    if (part_checksum(args, &dec, &has, err, sizeof err)) {
        sb_free(&dec);
        sb_reset(&partial);
        partial_checked = 0;
        emit(error_obj("GenericError", err), out);
        return 1;
    }
    if (partial.len + dec.len > QGA_REQUEST_MAX) {
        sb_free(&dec);
        sb_reset(&partial);
        partial_checked = 0;
        emit(error_obj("GenericError", "the request is longer than 1048576 bytes"), out);
        return 1;
    }
    if (dec.len)
        sb_append(&partial, dec.p, dec.len);
    sb_free(&dec);
    if (has)
        partial_checked = 1;
    if (!last || !last->b) {
        json *o = json_obj();

        json_obj_set(o, "return", json_obj());
        emit(o, out);
        return 1;
    }
    /* The whole request, handled as a line of its own. */
    whole = partial;
    sb_init(&partial);
    partial_checked = 0;
    if (whole.len == 0)
        emit(error_obj("GenericError", "the request in parts is empty"), out);
    else
        qga_handle(whole.p, whole.len, out);
    sb_free(&whole);
    return 1;
}

static void emit(json *resp, sbuf *out)
{
    if (delimit_next) {
        sb_putc(out, 0xFF);
        delimit_next = 0;
    }
    json_serialize(resp, out);
    sb_putc(out, '\n');
    json_free(resp);
}

void qga_handle(const char *line, size_t len, sbuf *out)
{
    const char *perr = NULL;
    json *req, *exec, *args, *id, *resp = NULL;
    char err[160];
    size_t k;

    req = json_parse(line, len, &perr);
    if (!req) {
        char msg[128];
        strcpy(msg, "JSON parse error: ");
        strncat(msg, perr, sizeof msg - strlen(msg) - 1);
        emit(error_obj("GenericError", msg), out);
        return;
    }
    exec = json_obj_get(req, "execute");
    if (req->type != J_OBJ || !exec || exec->type != J_STR) {
        json_free(req);
        emit(error_obj("GenericError", "Dictionary missing 'execute' key"), out);
        return;
    }
    args = json_obj_get(req, "arguments");
    if (args && args->type == J_NULL)
        args = NULL;
    if (args && args->type != J_OBJ) {
        json_free(req);
        emit(error_obj("GenericError", "'arguments' must be an object"), out);
        return;
    }

    if (strcmp(exec->s, QGA_REQUEST_PART) == 0) {
        request_part(args, out);
        json_free(req);
        return;
    }
    for (k = 0; k < ncmds; k++)
        if (strcmp(table[k].name, exec->s) == 0)
            break;

    if (k == ncmds) {
        char msg[160];
        strcpy(msg, "The command ");
        strncat(msg, exec->s, sizeof msg - strlen(msg) - 32);
        strcat(msg, " has not been found");
        resp = error_obj("CommandNotFound", msg);
    } else if (qga_frozen && (table[k].flags & QGA_BLOCK_FROZEN)) {
        char msg[160];

        strcpy(msg, "Command ");
        strncat(msg, exec->s, 80);
        strcat(msg, " has been disabled: the command is not allowed while the filesystem is frozen");
        resp = error_obj("GenericError", msg);
    } else {
        json *ret = NULL;

        err[0] = '\0';
        if (table[k].fn(args, &ret, err, sizeof err) == 0) {
            if (table[k].flags & QGA_NOREPLY) {
                json_free(ret);
                json_free(req);
                return;
            }
            resp = json_obj();
            json_obj_set(resp, "return", ret ? ret : json_obj());
        } else {
            json_free(ret);
            resp = error_obj("GenericError", err[0] ? err : "command failed");
        }
    }

    id = json_obj_get(req, "id");
    if (id) {
        /* Echo the id: move it out of the request into the response. */
        json *cp = (json *)qga_xmalloc(sizeof *cp);

        *cp = *id;
        memset(id, 0, sizeof *id);      /* json_free(req) must not free it */
        id->type = J_NULL;
        json_obj_set(resp, "id", cp);
    }
    json_free(req);
    emit(resp, out);
}

/* ---- argument helpers ---------------------------------------------------- */

static const json *find_arg(const json *args, const char *key)
{
    return args ? json_obj_get(args, key) : NULL;
}

static int bad_type(const char *key, const char *want, char *err, size_t errlen)
{
    return qga_seterr(err, errlen, "Invalid parameter type for '%s', expected: %s", key, want);
}

int qga_opt_int(const json *args, const char *key, qga_i64 *out, char *err, size_t errlen)
{
    const json *v = find_arg(args, key);

    if (!v)
        return 0;
    if (v->type != J_INT)
        return bad_type(key, "integer", err, errlen);
    *out = v->i;
    return 0;
}

int qga_need_int(const json *args, const char *key, qga_i64 *out, char *err, size_t errlen)
{
    if (!find_arg(args, key))
        return qga_seterr(err, errlen, "Parameter '%s' is missing", key);
    return qga_opt_int(args, key, out, err, errlen);
}

int qga_opt_str(const json *args, const char *key, const char **out, char *err, size_t errlen)
{
    const json *v = find_arg(args, key);

    if (!v)
        return 0;
    if (v->type != J_STR)
        return bad_type(key, "string", err, errlen);
    *out = v->s;
    return 0;
}

int qga_need_str(const json *args, const char *key, const char **out, char *err, size_t errlen)
{
    if (!find_arg(args, key))
        return qga_seterr(err, errlen, "Parameter '%s' is missing", key);
    return qga_opt_str(args, key, out, err, errlen);
}

int qga_opt_bool(const json *args, const char *key, int *out, char *err, size_t errlen)
{
    const json *v = find_arg(args, key);

    if (!v)
        return 0;
    if (v->type != J_BOOL)
        return bad_type(key, "boolean", err, errlen);
    *out = v->b;
    return 0;
}

/* ---- pollers ------------------------------------------------------------- */

#define MAX_POLLERS 8
static const qga_poller *pollers[MAX_POLLERS];
static size_t npollers = 0;

void qga_add_poller(const qga_poller *p)
{
    if (npollers < MAX_POLLERS)
        pollers[npollers++] = p;
}

void qga_poll_fill(fd_set *r, fd_set *w, int *maxfd)
{
    size_t k;

    for (k = 0; k < npollers; k++)
        pollers[k]->fill(r, w, maxfd);
}

void qga_poll_service(void)
{
    size_t k;

    for (k = 0; k < npollers; k++)
        pollers[k]->service();
}
