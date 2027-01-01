/* SPDX-License-Identifier: MIT
 * Minimal zero-dependency GLib subset for Windows builds of Purrallax Clay Studio.
 * Covers only the exact symbols used by ui/clay/purr_sys.h and ui/clay/purr_clay_studio.c.
 */
#ifndef PURR_GLIB_MINI_H
#define PURR_GLIB_MINI_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <direct.h>
#include <sys/stat.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int gboolean;
typedef char gchar;
typedef unsigned char guchar;
typedef unsigned char guint8;
typedef int gint;
typedef unsigned int guint;
typedef long glong;
typedef unsigned long gulong;
typedef int64_t gint64;
typedef uint64_t guint64;
typedef size_t gsize;
typedef ptrdiff_t gssize;
typedef void *gpointer;
typedef const void *gconstpointer;

#ifndef TRUE
#define TRUE 1
#endif
#ifndef FALSE
#define FALSE 0
#endif
#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef CLAMP
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))
#endif

#define GINT_TO_POINTER(i) ((gpointer)(intptr_t)(i))
#define GPOINTER_TO_INT(p) ((gint)(intptr_t)(p))

typedef void (*GDestroyNotify)(gpointer data);
typedef gpointer (*GThreadFunc)(gpointer data);
typedef void (*GFunc)(gpointer data, gpointer user_data);
typedef guint (*GHashFunc)(gconstpointer key);
typedef gboolean (*GEqualFunc)(gconstpointer a, gconstpointer b);

/* Memory */
static inline gpointer g_malloc(gsize n) { return malloc(n ? n : 1); }
static inline gpointer g_malloc0(gsize n) { return calloc(1, n ? n : 1); }
static inline gpointer g_realloc(gpointer p, gsize n) { return realloc(p, n ? n : 1); }
static inline void g_free(gpointer p) { free(p); }
#define g_new(type, n)  ((type *)g_malloc(sizeof(type) * (size_t)(n)))
#define g_new0(type, n) ((type *)g_malloc0(sizeof(type) * (size_t)(n)))

/* Strings */
static inline gchar *g_strdup(const gchar *s) {
    if (!s) return NULL;
    size_t l = strlen(s);
    gchar *o = (gchar *)malloc(l + 1);
    if (o) memcpy(o, s, l + 1);
    return o;
}
static inline gsize g_strlcpy(gchar *dst, const gchar *src, gsize sz) {
    if (!src) src = "";
    size_t sl = strlen(src);
    if (dst && sz > 0) {
        size_t cp = sl < sz - 1 ? sl : sz - 1;
        memcpy(dst, src, cp);
        dst[cp] = '\0';
    }
    return sl;
}
static inline gboolean g_str_has_prefix(const gchar *s, const gchar *p) {
    if (!s || !p) return FALSE;
    return strncmp(s, p, strlen(p)) == 0;
}
static inline gboolean g_str_has_suffix(const gchar *s, const gchar *suf) {
    if (!s || !suf) return FALSE;
    size_t sl = strlen(s), sufl = strlen(suf);
    if (sufl > sl) return FALSE;
    return strcmp(s + sl - sufl, suf) == 0;
}
static inline gint g_ascii_strcasecmp(const gchar *a, const gchar *b) {
    if (!a) a = "";
    if (!b) b = "";
    return _stricmp(a, b);
}
static inline const char *purr_strcasestr(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    if (!*needle) return hay;
    size_t nl = strlen(needle);
    for (; *hay; hay++) {
        if (_strnicmp(hay, needle, nl) == 0) return hay;
    }
    return NULL;
}
#ifndef strcasestr
#define strcasestr purr_strcasestr
#endif
static inline gchar *g_ascii_strdown(const gchar *s, gssize len) {
    if (!s) return NULL;
    size_t n = (len < 0) ? strlen(s) : (size_t)len;
    gchar *o = (gchar *)malloc(n + 1);
    if (!o) return NULL;
    for (size_t i = 0; i < n; i++) o[i] = (gchar)tolower((unsigned char)s[i]);
    o[n] = '\0';
    return o;
}
static inline gchar *g_ascii_strup(const gchar *s, gssize len) {
    if (!s) return NULL;
    size_t n = (len < 0) ? strlen(s) : (size_t)len;
    gchar *o = (gchar *)malloc(n + 1);
    if (!o) return NULL;
    for (size_t i = 0; i < n; i++) o[i] = (gchar)toupper((unsigned char)s[i]);
    o[n] = '\0';
    return o;
}
static inline gboolean g_str_equal(gconstpointer a, gconstpointer b) {
    return strcmp((const char *)a, (const char *)b) == 0;
}
static inline guint g_str_hash(gconstpointer v) {
    const unsigned char *s = (const unsigned char *)v;
    guint h = 5381u;
    while (s && *s) { h = ((h << 5) + h) ^ *s++; }
    return h;
}
static inline gboolean g_utf8_validate(const gchar *s, gssize max_len, const gchar **end) {
    (void)max_len;
    if (end) *end = s ? s + strlen(s) : NULL;
    return s != NULL;
}
static inline gchar *g_utf8_make_valid(const gchar *s, gssize len) {
    if (!s) return g_strdup("");
    size_t n = (len < 0) ? strlen(s) : (size_t)len;
    gchar *o = (gchar *)malloc(n + 1);
    if (!o) return NULL;
    memcpy(o, s, n);
    o[n] = '\0';
    return o;
}
static inline glong g_utf8_strlen(const gchar *p, gssize max) {
    if (!p) return 0;
    glong n = 0;
    size_t i = 0;
    size_t lim = (max < 0) ? strlen(p) : (size_t)max;
    while (i < lim && p[i]) {
        if (((unsigned char)p[i] & 0xC0) != 0x80) n++;
        i++;
    }
    return n;
}
static inline gchar *g_utf8_offset_to_pointer(const gchar *str, glong offset) {
    if (!str) return NULL;
    const unsigned char *p = (const unsigned char *)str;
    glong cur = 0;
    while (*p && cur < offset) {
        p++;
        while (*p && ((*p & 0xC0) == 0x80)) p++;
        cur++;
    }
    return (gchar *)p;
}

/* Environment & paths */
static inline const gchar *g_getenv(const gchar *var) {
    static char buf[512];
    DWORD n = GetEnvironmentVariableA(var, buf, (DWORD)sizeof(buf));
    return (n > 0 && n < sizeof(buf)) ? buf : NULL;
}
static inline const gchar *g_get_home_dir(void) {
    const char *u = g_getenv("USERPROFILE");
    return u ? u : "C:\\";
}
static inline const gchar *g_get_user_name(void) {
    static char u[128];
    DWORD sz = (DWORD)sizeof(u);
    if (GetUserNameA(u, &sz)) return u;
    return "user";
}
static inline const gchar *g_get_user_cache_dir(void) {
    const char *l = g_getenv("LOCALAPPDATA");
    return l ? l : g_get_home_dir();
}
static inline const gchar *g_get_user_config_dir(void) {
    const char *a = g_getenv("APPDATA");
    return a ? a : g_get_home_dir();
}
static inline const gchar *g_get_user_data_dir(void) {
    const char *l = g_getenv("LOCALAPPDATA");
    return l ? l : g_get_home_dir();
}
static inline gchar *g_build_filename(const gchar *first, ...) {
    char buf[2048];
    buf[0] = '\0';
    va_list ap;
    va_start(ap, first);
    const char *part = first;
    while (part) {
        if (part[0]) {
            size_t bl = strlen(buf);
            if (bl > 0 && buf[bl - 1] != '/' && buf[bl - 1] != '\\' && bl + 1 < sizeof(buf)) {
                buf[bl++] = '\\';
                buf[bl] = '\0';
            }
            size_t pl = strlen(part);
            if (bl + pl + 1 < sizeof(buf)) memcpy(buf + bl, part, pl + 1);
        }
        part = va_arg(ap, const char *);
    }
    va_end(ap);
    return g_strdup(buf);
}
static inline gchar *g_path_get_basename(const gchar *path) {
    if (!path || !path[0]) return g_strdup(".");
    const char *s1 = strrchr(path, '/');
    const char *s2 = strrchr(path, '\\');
    const char *s = (s1 > s2) ? s1 : s2;
    return g_strdup(s ? s + 1 : path);
}
static inline gint g_mkdir_with_parents(const gchar *path, gint mode) {
    (void)mode;
    if (!path || !path[0]) return -1;
    char tmp[1024];
    g_strlcpy(tmp, path, sizeof(tmp));
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char save = *p; *p = '\0';
            if (!(strlen(tmp) == 2 && tmp[1] == ':')) _mkdir(tmp);
            *p = save;
        }
    }
    _mkdir(tmp);
    return 0;
}

typedef enum {
    G_FILE_TEST_IS_REGULAR = 1 << 0,
    G_FILE_TEST_IS_DIR     = 1 << 2,
    G_FILE_TEST_EXISTS     = 1 << 4
} GFileTest;

static inline gboolean g_file_test(const gchar *path, GFileTest test) {
    if (!path || !path[0]) return FALSE;
    wchar_t wp[1024];
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 1024) <= 0) return FALSE;
    DWORD attr = GetFileAttributesW(wp);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;
    if (test == G_FILE_TEST_EXISTS) return TRUE;
    if (test == G_FILE_TEST_IS_DIR) return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (test == G_FILE_TEST_IS_REGULAR) return (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
    return TRUE;
}

/* Time */
static inline gint64 g_get_monotonic_time(void) {
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (gint64)(((double)c.QuadPart * 1000000.0) / (double)f.QuadPart);
}
static inline void g_usleep(gulong us) {
    DWORD ms = (DWORD)((us + 999) / 1000);
    Sleep(ms > 0 ? ms : 1);
}

/* GPtrArray */
typedef struct {
    gpointer *pdata;
    guint len;
    guint cap;
    GDestroyNotify free_func;
} GPtrArray;

static inline GPtrArray *g_ptr_array_new_with_free_func(GDestroyNotify fn) {
    GPtrArray *a = g_new0(GPtrArray, 1);
    a->free_func = fn;
    return a;
}
static inline void g_ptr_array_add(GPtrArray *a, gpointer data) {
    if (!a) return;
    if (a->len >= a->cap) {
        guint nc = a->cap ? a->cap * 2 : 16;
        a->pdata = (gpointer *)realloc(a->pdata, sizeof(gpointer) * nc);
        a->cap = nc;
    }
    a->pdata[a->len++] = data;
}
static inline void g_ptr_array_set_size(GPtrArray *a, guint n) {
    if (!a) return;
    if (n < a->len) {
        for (guint i = n; i < a->len; i++) {
            if (a->free_func && a->pdata[i]) a->free_func(a->pdata[i]);
            a->pdata[i] = NULL;
        }
        a->len = n;
    } else if (n > a->len) {
        if (n > a->cap) {
            a->pdata = (gpointer *)realloc(a->pdata, sizeof(gpointer) * n);
            a->cap = n;
        }
        for (guint i = a->len; i < n; i++) a->pdata[i] = NULL;
        a->len = n;
    }
}
static inline gpointer *g_ptr_array_free(GPtrArray *a, gboolean free_seg) {
    if (!a) return NULL;
    gpointer *seg = a->pdata;
    if (free_seg) {
        if (a->free_func) {
            for (guint i = 0; i < a->len; i++) if (a->pdata[i]) a->free_func(a->pdata[i]);
        }
        free(a->pdata);
        seg = NULL;
    }
    free(a);
    return seg;
}

/* GByteArray */
typedef struct {
    guint8 *data;
    guint len;
    guint cap;
} GByteArray;

static inline GByteArray *g_byte_array_new(void) { return g_new0(GByteArray, 1); }
static inline GByteArray *g_byte_array_append(GByteArray *b, const guint8 *data, guint len) {
    if (!b || len == 0) return b;
    if (b->len + len > b->cap) {
        guint nc = b->cap ? b->cap * 2 : 1024;
        while (nc < b->len + len) nc *= 2;
        b->data = (guint8 *)realloc(b->data, nc);
        b->cap = nc;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    return b;
}
static inline guint8 *g_byte_array_free(GByteArray *b, gboolean free_seg) {
    if (!b) return NULL;
    guint8 *d = b->data;
    if (free_seg) { free(d); d = NULL; }
    free(b);
    return d;
}

/* GHashTable (string keys via open addressing) */
typedef struct {
    gpointer key;
    gpointer val;
    unsigned char state; /* 0=empty, 1=used, 2=tombstone */
} _GHashSlot;

typedef struct {
    _GHashSlot *slots;
    guint cap;
    guint len;
    GHashFunc hash_fn;
    GEqualFunc eq_fn;
    GDestroyNotify key_destroy;
    GDestroyNotify val_destroy;
} GHashTable;

static inline GHashTable *g_hash_table_new_full(GHashFunc hf, GEqualFunc ef, GDestroyNotify kd, GDestroyNotify vd) {
    GHashTable *ht = g_new0(GHashTable, 1);
    ht->cap = 64;
    ht->slots = g_new0(_GHashSlot, ht->cap);
    ht->hash_fn = hf ? hf : g_str_hash;
    ht->eq_fn = ef ? ef : g_str_equal;
    ht->key_destroy = kd;
    ht->val_destroy = vd;
    return ht;
}
static inline void _g_ht_grow(GHashTable *ht) {
    guint ncap = ht->cap * 2;
    _GHashSlot *ns = g_new0(_GHashSlot, ncap);
    for (guint i = 0; i < ht->cap; i++) {
        if (ht->slots[i].state == 1) {
            guint idx = ht->hash_fn(ht->slots[i].key) % ncap;
            while (ns[idx].state == 1) idx = (idx + 1) % ncap;
            ns[idx] = ht->slots[i];
        }
    }
    free(ht->slots);
    ht->slots = ns;
    ht->cap = ncap;
}
static inline void g_hash_table_insert(GHashTable *ht, gpointer key, gpointer val) {
    if (!ht) return;
    if ((ht->len + 1) * 2 >= ht->cap) _g_ht_grow(ht);
    guint idx = ht->hash_fn(key) % ht->cap;
    guint first_tomb = ht->cap;
    for (;;) {
        if (ht->slots[idx].state == 1) {
            if (ht->eq_fn(ht->slots[idx].key, key)) {
                if (ht->key_destroy && ht->slots[idx].key != key) ht->key_destroy(ht->slots[idx].key);
                if (ht->val_destroy && ht->slots[idx].val != val) ht->val_destroy(ht->slots[idx].val);
                ht->slots[idx].key = key;
                ht->slots[idx].val = val;
                return;
            }
        } else if (ht->slots[idx].state == 2) {
            if (first_tomb == ht->cap) first_tomb = idx;
        } else {
            guint dst = (first_tomb < ht->cap) ? first_tomb : idx;
            ht->slots[dst].key = key;
            ht->slots[dst].val = val;
            ht->slots[dst].state = 1;
            ht->len++;
            return;
        }
        idx = (idx + 1) % ht->cap;
    }
}
static inline gpointer g_hash_table_lookup(GHashTable *ht, gconstpointer key) {
    if (!ht || !key) return NULL;
    guint idx = ht->hash_fn(key) % ht->cap;
    for (guint n = 0; n < ht->cap; n++) {
        if (ht->slots[idx].state == 0) return NULL;
        if (ht->slots[idx].state == 1 && ht->eq_fn(ht->slots[idx].key, key)) return ht->slots[idx].val;
        idx = (idx + 1) % ht->cap;
    }
    return NULL;
}
static inline gboolean g_hash_table_contains(GHashTable *ht, gconstpointer key) {
    if (!ht || !key) return FALSE;
    guint idx = ht->hash_fn(key) % ht->cap;
    for (guint n = 0; n < ht->cap; n++) {
        if (ht->slots[idx].state == 0) return FALSE;
        if (ht->slots[idx].state == 1 && ht->eq_fn(ht->slots[idx].key, key)) return TRUE;
        idx = (idx + 1) % ht->cap;
    }
    return FALSE;
}
static inline gboolean g_hash_table_remove(GHashTable *ht, gconstpointer key) {
    if (!ht || !key) return FALSE;
    guint idx = ht->hash_fn(key) % ht->cap;
    for (guint n = 0; n < ht->cap; n++) {
        if (ht->slots[idx].state == 0) return FALSE;
        if (ht->slots[idx].state == 1 && ht->eq_fn(ht->slots[idx].key, key)) {
            if (ht->key_destroy) ht->key_destroy(ht->slots[idx].key);
            if (ht->val_destroy) ht->val_destroy(ht->slots[idx].val);
            ht->slots[idx].key = NULL;
            ht->slots[idx].val = NULL;
            ht->slots[idx].state = 2;
            ht->len--;
            return TRUE;
        }
        idx = (idx + 1) % ht->cap;
    }
    return FALSE;
}
static inline guint g_hash_table_size(const GHashTable *ht) { return ht ? ht->len : 0; }
static inline void g_hash_table_remove_all(GHashTable *ht) {
    if (!ht) return;
    for (guint i = 0; i < ht->cap; i++) {
        if (ht->slots[i].state == 1) {
            if (ht->key_destroy) ht->key_destroy(ht->slots[i].key);
            if (ht->val_destroy) ht->val_destroy(ht->slots[i].val);
        }
        ht->slots[i].key = NULL;
        ht->slots[i].val = NULL;
        ht->slots[i].state = 0;
    }
    ht->len = 0;
}
static inline void g_hash_table_destroy(GHashTable *ht) {
    if (!ht) return;
    for (guint i = 0; i < ht->cap; i++) {
        if (ht->slots[i].state == 1) {
            if (ht->key_destroy) ht->key_destroy(ht->slots[i].key);
            if (ht->val_destroy) ht->val_destroy(ht->slots[i].val);
        }
    }
    free(ht->slots);
    free(ht);
}

/* GMutex */
typedef struct { CRITICAL_SECTION cs; } GMutex;
static inline void g_mutex_init(GMutex *m) { InitializeCriticalSection(&m->cs); }
static inline void g_mutex_clear(GMutex *m) { DeleteCriticalSection(&m->cs); }
static inline void g_mutex_lock(GMutex *m) { EnterCriticalSection(&m->cs); }
static inline void g_mutex_unlock(GMutex *m) { LeaveCriticalSection(&m->cs); }

/* GThread */
typedef struct { HANDLE h; } GThread;
typedef struct { GThreadFunc fn; gpointer arg; } _GThrArg;
static inline DWORD WINAPI _g_thr_tramp(LPVOID p) {
    _GThrArg *a = (_GThrArg *)p;
    GThreadFunc fn = a->fn;
    gpointer arg = a->arg;
    free(a);
    fn(arg);
    return 0;
}
static inline GThread *g_thread_new(const gchar *name, GThreadFunc fn, gpointer data) {
    (void)name;
    _GThrArg *a = g_new0(_GThrArg, 1);
    a->fn = fn; a->arg = data;
    GThread *t = g_new0(GThread, 1);
    t->h = CreateThread(NULL, 0, _g_thr_tramp, a, 0, NULL);
    return t;
}
static inline void g_thread_unref(GThread *t) {
    if (!t) return;
    if (t->h) CloseHandle(t->h);
    free(t);
}

/* GThreadPool (bounded worker queue using Win32 mutex + semaphore) */
typedef struct _GPoolNode { gpointer data; struct _GPoolNode *next; } _GPoolNode;
typedef struct {
    GFunc fn;
    gpointer ud;
    GMutex lock;
    HANDLE sem;
    _GPoolNode *head, *tail;
    HANDLE *threads;
    gint nthreads;
    volatile LONG stop;
} GThreadPool;

static inline DWORD WINAPI _g_pool_worker(LPVOID p) {
    GThreadPool *pool = (GThreadPool *)p;
    for (;;) {
        WaitForSingleObject(pool->sem, INFINITE);
        if (pool->stop) {
            g_mutex_lock(&pool->lock);
            int empty = (pool->head == NULL);
            g_mutex_unlock(&pool->lock);
            if (empty) break;
        }
        g_mutex_lock(&pool->lock);
        _GPoolNode *n = pool->head;
        if (n) {
            pool->head = n->next;
            if (!pool->head) pool->tail = NULL;
        }
        g_mutex_unlock(&pool->lock);
        if (n) {
            gpointer d = n->data;
            free(n);
            pool->fn(d, pool->ud);
        }
    }
    return 0;
}
static inline GThreadPool *g_thread_pool_new(GFunc fn, gpointer ud, gint max_threads, gboolean exclusive, void **err) {
    (void)exclusive; (void)err;
    if (max_threads < 1) max_threads = 1;
    GThreadPool *pool = g_new0(GThreadPool, 1);
    pool->fn = fn; pool->ud = ud; pool->nthreads = max_threads;
    g_mutex_init(&pool->lock);
    pool->sem = CreateSemaphoreW(NULL, 0, 100000, NULL);
    pool->threads = g_new0(HANDLE, max_threads);
    for (gint i = 0; i < max_threads; i++)
        pool->threads[i] = CreateThread(NULL, 0, _g_pool_worker, pool, 0, NULL);
    return pool;
}
static inline gboolean g_thread_pool_push(GThreadPool *pool, gpointer data, void **err) {
    (void)err;
    if (!pool || pool->stop) return FALSE;
    _GPoolNode *n = g_new0(_GPoolNode, 1);
    n->data = data;
    g_mutex_lock(&pool->lock);
    if (pool->tail) pool->tail->next = n; else pool->head = n;
    pool->tail = n;
    g_mutex_unlock(&pool->lock);
    ReleaseSemaphore(pool->sem, 1, NULL);
    return TRUE;
}
static inline void g_thread_pool_free(GThreadPool *pool, gboolean immediate, gboolean wait_) {
    (void)immediate;
    if (!pool) return;
    InterlockedExchange(&pool->stop, 1);
    ReleaseSemaphore(pool->sem, pool->nthreads, NULL);
    if (wait_) {
        for (gint i = 0; i < pool->nthreads; i++) {
            if (pool->threads[i]) WaitForSingleObject(pool->threads[i], 3000);
        }
    }
    for (gint i = 0; i < pool->nthreads; i++) if (pool->threads[i]) CloseHandle(pool->threads[i]);
    free(pool->threads);
    CloseHandle(pool->sem);
    g_mutex_clear(&pool->lock);
    while (pool->head) { _GPoolNode *n = pool->head; pool->head = n->next; free(n); }
    free(pool);
}

/* Misc stubs used by Clay Studio */
static inline void g_object_unref(gpointer o) { (void)o; }
typedef int GSpawnFlags;
#define G_SPAWN_SEARCH_PATH 0
static inline gboolean g_spawn_sync(const gchar *wd, gchar **argv, gchar **env, GSpawnFlags flags,
                                    gpointer setup, gpointer ud, gchar **out, gchar **err,
                                    gint *status, void **gerr) {
    (void)wd; (void)env; (void)flags; (void)setup; (void)ud;
    (void)out; (void)err; (void)status; (void)gerr;
    if (argv && argv[0] && strcmp(argv[0], "cp") == 0 && argv[1] && argv[2] && argv[3]) {
        wchar_t ws[1024], wd2[1024];
        MultiByteToWideChar(CP_UTF8, 0, argv[2], -1, ws, 1024);
        MultiByteToWideChar(CP_UTF8, 0, argv[3], -1, wd2, 1024);
        return CopyFileW(ws, wd2, TRUE) ? TRUE : FALSE;
    }
    return FALSE;
}

#ifdef __cplusplus
}
#endif
#endif /* PURR_GLIB_MINI_H */
