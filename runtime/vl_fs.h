/*
 * vl_fs.h — Velo 1.0 Zero-Dependency High-Throughput Native File Copy Engine
 *
 * Implements 3 genuine acceleration tiers without faking durability:
 *   1) Same-volume APFS Copy-on-Write via clonefile(2)  [O(1), < 1 ms]
 *   2) Cross-volume Delta Block-Skip (1 MB chunk diff) [skips unchanged blocks]
 *   3) Cross-volume 2-thread Lock-Free 16x1MB Ring Engine + F_RDAHEAD
 */
#ifndef VL_FS_H
#define VL_FS_H

#include <stdatomic.h>

#if defined(__APPLE__) || defined(__unix__)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <sys/clonefile.h>
#include <sys/mount.h>
#if !TARGET_OS_IPHONE
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif
#endif

enum {
    VL_COPY_IDLE     = 0,
    VL_COPY_COPYING  = 1,
    VL_COPY_FLUSHING = 2,
    VL_COPY_DONE     = 3,
    VL_COPY_ERROR    = 4,
    VL_COPY_CANCELED = 5
};

enum {
    VL_FS_FLAG_NOCACHE = 1 << 0,
    VL_FS_FLAG_DELTA   = 1 << 1,
    VL_FS_FLAG_HASH    = 1 << 2,
    VL_FS_FLAG_FSYNC   = 1 << 3
};

#define VL_FS_RING_SLOTS 16
#define VL_FS_CHUNK_BYTES (1024u * 1024u)

#if defined(__APPLE__) || defined(__unix__)

static inline uint64_t vl_fs_hash_chunk(uint64_t h, const uint8_t *buf, size_t len) {
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t w;
        memcpy(&w, buf + i, 8);
        h ^= w;
        h *= 1099511628211ULL;
    }
    for (; i < len; i++) {
        h ^= buf[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static inline double vl_fs_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

typedef struct {
    _Atomic int state;
    _Atomic int cancel_req;
    _Atomic uint64_t total_bytes;
    _Atomic uint64_t done_bytes;
    _Atomic uint64_t hash64;
    _Atomic uint32_t speed_mbs_x100;
    _Atomic uint32_t write_ms_x100;
    _Atomic uint32_t elapsed_ms_x100;
    pthread_mutex_t str_mu;
    char mode_str[128];
    char err_str[256];
} VlCopyEngine;

static VlCopyEngine g_vl_copy = {
    .state = VL_COPY_IDLE,
    .cancel_req = 0,
    .total_bytes = 0,
    .done_bytes = 0,
    .hash64 = 0,
    .speed_mbs_x100 = 0,
    .write_ms_x100 = 0,
    .elapsed_ms_x100 = 0,
    .str_mu = PTHREAD_MUTEX_INITIALIZER,
    .mode_str = "Idle",
    .err_str = ""
};

static inline void vl_fs_set_strs(const char *mode_s, const char *err_s) {
    pthread_mutex_lock(&g_vl_copy.str_mu);
    if (mode_s) snprintf(g_vl_copy.mode_str, sizeof(g_vl_copy.mode_str), "%s", mode_s);
    if (err_s) snprintf(g_vl_copy.err_str, sizeof(g_vl_copy.err_str), "%s", err_s);
    pthread_mutex_unlock(&g_vl_copy.str_mu);
}

static inline bool vl_fs_ensure_dir_p(const char *dir) {
    if (!dir || dir[0] == '\0') return false;
    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') tmp[--len] = '\0';
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
    return true;
}

static inline bool vl_fs_join_dest(const char *src, const char *dst_dir, char *out, size_t cap) {
    if (!src || !src[0] || !dst_dir || !dst_dir[0]) return false;
    char sbuf[512];
    snprintf(sbuf, sizeof(sbuf), "%s", src);
    size_t slen = strlen(sbuf);
    while (slen > 1 && sbuf[slen - 1] == '/') sbuf[--slen] = '\0';
    const char *base = strrchr(sbuf, '/');
    base = (base && strcmp(sbuf, "/") != 0) ? (base + 1) : sbuf;
    if (!base[0] || strcmp(base, "/") == 0) return false;
    size_t dlen = strlen(dst_dir);
    while (dlen > 1 && dst_dir[dlen - 1] == '/') dlen--;
    int n = snprintf(out, cap, "%.*s/%s", (int)dlen, dst_dir, base);
    return n > 0 && (size_t)n < cap;
}

static inline void vl_fs_trim_slashes(char *p) {
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') p[--n] = '\0';
}

static inline void vl_fs_resolve_path(const char *in, char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = '\0';
    #if defined(PATH_MAX)
    char resolved[PATH_MAX];
    if (realpath(in, resolved) != NULL) {
        snprintf(out, cap, "%s", resolved);
        vl_fs_trim_slashes(out);
        return;
    }
    char probe[PATH_MAX];
    snprintf(probe, sizeof(probe), "%s", in);
    vl_fs_trim_slashes(probe);
    size_t plen = strlen(probe);
    for (size_t i = plen; i > 0; i--) {
        if (probe[i] == '/') {
            probe[i] = '\0';
            if (realpath(probe, resolved) != NULL) {
                const char *tail = probe + i + 1;
                snprintf(out, cap, "%s/%s", strcmp(resolved, "/") == 0 ? "" : resolved, tail);
                vl_fs_trim_slashes(out);
                return;
            }
            probe[i] = '/';
        }
    }
    #endif
    snprintf(out, cap, "%s", in);
    vl_fs_trim_slashes(out);
}

static inline bool vl_fs_dst_inside_src(const char *src, const char *dst_dir) {
    char sr[1024], dr[1024];
    vl_fs_resolve_path(src, sr, sizeof(sr));
    vl_fs_resolve_path(dst_dir, dr, sizeof(dr));
    size_t sl = strlen(sr);
    if (sl == 0) return false;
    if (strcmp(dr, sr) == 0) return true;
    if (strcmp(sr, "/") == 0) return true;
    return strncmp(dr, sr, sl) == 0 && dr[sl] == '/';
}

static inline void vl_fs_rm_rf(const char *path, int depth) {
    if (!path || depth > 64) return;
    size_t len = strlen(path);
    if (len < 5 || strcmp(path, "/") == 0 || strcmp(path, ".") == 0 || strcmp(path, "..") == 0) return;
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (!S_ISDIR(st.st_mode)) {
        unlink(path);
        return;
    }
    DIR *dp = opendir(path);
    if (dp) {
        struct dirent *de;
        char child[2048];
        while ((de = readdir(dp)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            int n = snprintf(child, sizeof(child), "%s/%s", path, de->d_name);
            if (n > 0 && (size_t)n < sizeof(child)) vl_fs_rm_rf(child, depth + 1);
        }
        closedir(dp);
    }
    rmdir(path);
}

static inline void vl_fs_dir_stats(const char *dir, uint64_t *out_bytes, uint64_t *out_files, int depth) {
    if (!dir || depth > 64) return;
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *de;
    char child[2048];
    while ((de = readdir(dp)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        int n = snprintf(child, sizeof(child), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if (lstat(child, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            *out_bytes += (uint64_t)st.st_size;
            *out_files += 1;
        } else if (S_ISDIR(st.st_mode)) {
            vl_fs_dir_stats(child, out_bytes, out_files, depth + 1);
        }
    }
    closedir(dp);
}

static inline void vl_fs_fsync_tree(const char *dir, int depth) {
    if (!dir || depth > 64) return;
    if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) return;
    DIR *dp = opendir(dir);
    if (!dp) return;
    struct dirent *de;
    char child[2048];
    while ((de = readdir(dp)) != NULL) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) break;
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        int n = snprintf(child, sizeof(child), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;
        struct stat st;
        if (lstat(child, &st) != 0) continue;
        if (S_ISREG(st.st_mode)) {
            int fd = open(child, O_RDONLY);
            if (fd >= 0) { (void)fsync(fd); close(fd); }
        } else if (S_ISDIR(st.st_mode)) {
            vl_fs_fsync_tree(child, depth + 1);
        }
    }
    closedir(dp);
}

typedef struct {
    char src[512];
    char dst_dir[512];
    int flags;
    bool is_bench_cp;
} VlCopyJob;

typedef struct {
    int src_fd;
    uint8_t *slots[VL_FS_RING_SLOTS];
    size_t slot_len[VL_FS_RING_SLOTS];
    _Atomic uint64_t head;
    _Atomic uint64_t tail;
    _Atomic int reader_done;
    _Atomic int reader_err;
    bool compute_hash;
    uint64_t init_hash;
    uint64_t fnv_hash;
} VlRingCtx;

static void *vl_fs_reader_thread(void *arg) {
    VlRingCtx *rc = (VlRingCtx *)arg;
    uint64_t h = rc->init_hash;
    for (;;) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) break;
        uint64_t head = atomic_load_explicit(&rc->head, memory_order_relaxed);
        while (head - atomic_load_explicit(&rc->tail, memory_order_acquire) >= VL_FS_RING_SLOTS) {
            if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) goto out;
            struct timespec req = {0, 200000};
            nanosleep(&req, NULL);
        }
        uint8_t *buf = rc->slots[head % VL_FS_RING_SLOTS];
        size_t got_total = 0;
        while (got_total < VL_FS_CHUNK_BYTES) {
            ssize_t r = read(rc->src_fd, buf + got_total, VL_FS_CHUNK_BYTES - got_total);
            if (r > 0) {
                got_total += (size_t)r;
            } else if (r == 0) {
                break;
            } else if (errno == EINTR) {
                continue;
            } else {
                atomic_store_explicit(&rc->reader_err, errno ? errno : EIO, memory_order_release);
                goto out;
            }
        }
        if (got_total == 0) break;
        if (rc->compute_hash) {
            h = vl_fs_hash_chunk(h, buf, got_total);
        }
        rc->slot_len[head % VL_FS_RING_SLOTS] = got_total;
        atomic_store_explicit(&rc->head, head + 1, memory_order_release);
    }
out:
    rc->fnv_hash = h;
    atomic_store_explicit(&rc->reader_done, 1, memory_order_release);
    return NULL;
}

static inline bool vl_fs_write_all(int fd, const uint8_t *buf, size_t len, bool *nocache_active) {
    size_t off = 0;
    while (off < len) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) return false;
        ssize_t w = write(fd, buf + off, len - off);
        if (w > 0) {
            off += (size_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && errno == EINVAL && nocache_active && *nocache_active) {
            #ifdef F_NOCACHE
            (void)fcntl(fd, F_NOCACHE, 0);
            #endif
            *nocache_active = false;
            continue;
        } else {
            return false;
        }
    }
    return true;
}

static inline int vl_fs_open_dst_prealloc(const char *dst_path, uint64_t total, int flags,
                                            bool *out_nocache, bool *out_prealloc) {
    int dfd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0) return -1;

    bool do_prealloc = false;
    #if defined(__APPLE__) && defined(F_PREALLOCATE)
    if (total > 0) {
        struct statfs sfs;
        do_prealloc = true;
        if (fstatfs(dfd, &sfs) == 0) {
            if (strcmp(sfs.f_fstypename, "msdos") == 0 ||
                strcmp(sfs.f_fstypename, "exfat") == 0) {
                do_prealloc = false;
            }
        }
        if (do_prealloc) {
            fstore_t fstore = {
                .fst_flags = F_ALLOCATECONTIG | F_ALLOCATEALL,
                .fst_posmode = F_PEOFPOSMODE,
                .fst_offset = 0,
                .fst_length = (off_t)total,
                .fst_bytesalloc = 0
            };
            if (fcntl(dfd, F_PREALLOCATE, &fstore) == -1) {
                fstore.fst_flags = F_ALLOCATEALL;
                if (fcntl(dfd, F_PREALLOCATE, &fstore) == -1) {
                    do_prealloc = false;
                }
            }
        }
    }
    #else
    (void)total;
    #endif

    bool nocache = (flags & VL_FS_FLAG_NOCACHE) != 0;
    #if defined(__APPLE__) && defined(F_NOCACHE)
    if (nocache) {
        if (fcntl(dfd, F_NOCACHE, 1) == -1) nocache = false;
    }
    #else
    nocache = false;
    #endif

    if (out_nocache) *out_nocache = nocache;
    if (out_prealloc) *out_prealloc = do_prealloc;
    return dfd;
}

static inline bool vl_fs_ring_transfer(int sfd, int dfd, uint8_t *const slots[VL_FS_RING_SLOTS],
                                        bool compute_hash, uint64_t init_hash, bool *nocache,
                                        uint64_t done_base, double t0,
                                        uint64_t *out_written, uint64_t *out_hash, int *out_err) {
    VlRingCtx rc;
    memset(&rc, 0, sizeof(rc));
    rc.src_fd = sfd;
    rc.compute_hash = compute_hash;
    rc.init_hash = init_hash;
    for (int i = 0; i < VL_FS_RING_SLOTS; i++) rc.slots[i] = slots[i];

    pthread_t rth;
    if (pthread_create(&rth, NULL, vl_fs_reader_thread, &rc) != 0) {
        if (out_err) *out_err = errno ? errno : EAGAIN;
        return false;
    }

    uint64_t written_total = 0;
    bool write_ok = true;
    for (;;) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            write_ok = false; break;
        }
        uint64_t tail = atomic_load_explicit(&rc.tail, memory_order_relaxed);
        uint64_t head = atomic_load_explicit(&rc.head, memory_order_acquire);
        if (tail < head) {
            size_t len = rc.slot_len[tail % VL_FS_RING_SLOTS];
            const uint8_t *buf = rc.slots[tail % VL_FS_RING_SLOTS];
            if (!vl_fs_write_all(dfd, buf, len, nocache)) {
                write_ok = false; break;
            }
            written_total += len;
            atomic_store_explicit(&rc.tail, tail + 1, memory_order_release);
            uint64_t cum = done_base + written_total;
            atomic_store_explicit(&g_vl_copy.done_bytes, cum, memory_order_release);
            double dt_ms = vl_fs_now_ms() - t0;
            if (dt_ms < 0.5) dt_ms = 0.5;
            double mbs = ((double)cum / (1024.0 * 1024.0)) / (dt_ms / 1000.0);
            atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(dt_ms * 100.0), memory_order_relaxed);
        } else {
            if (atomic_load_explicit(&rc.reader_done, memory_order_acquire)) {
                head = atomic_load_explicit(&rc.head, memory_order_acquire);
                if (tail >= head) break;
            } else {
                struct timespec req = {0, 150000};
                nanosleep(&req, NULL);
            }
        }
    }

    pthread_join(rth, NULL);
    int rerr = atomic_load_explicit(&rc.reader_err, memory_order_acquire);
    if (out_written) *out_written = written_total;
    if (out_hash) *out_hash = rc.fnv_hash;
    if (out_err) *out_err = rerr ? rerr : (write_ok ? 0 : (errno ? errno : EIO));
    return write_ok && rerr == 0;
}

static inline void vl_fs_run_delta_or_ring(const VlCopyJob *job, const char *dst_path,
                                           const struct stat *src_st, double t0) {
    uint64_t total = (uint64_t)src_st->st_size;

    /* Tier 2: Delta Block-Skip if destination exists with exact matching size */
    struct stat dst_st;
    if ((job->flags & VL_FS_FLAG_DELTA) && stat(dst_path, &dst_st) == 0 &&
        S_ISREG(dst_st.st_mode) && (uint64_t)dst_st.st_size == total && total > 0) {
        int sfd = open(job->src, O_RDONLY);
        int dfd = open(dst_path, O_RDWR);
        if (sfd >= 0 && dfd >= 0) {
            #ifdef F_RDAHEAD
            (void)fcntl(sfd, F_RDAHEAD, 1);
            (void)fcntl(dfd, F_RDAHEAD, 1);
            #endif
            void *bsrc_v = NULL, *bdst_v = NULL;
            if (posix_memalign(&bsrc_v, 4096, VL_FS_CHUNK_BYTES) == 0 &&
                posix_memalign(&bdst_v, 4096, VL_FS_CHUNK_BYTES) == 0) {
                uint8_t *bsrc = (uint8_t *)bsrc_v;
                uint8_t *bdst = (uint8_t *)bdst_v;
                uint64_t offset = 0;
                uint64_t changed_chunks = 0;
                uint64_t h = 14695981039346656037ULL;
                bool ok = true;
                vl_fs_set_strs("Delta Block-Skip Sync", "");

                while (offset < total) {
                    if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
                        ok = false; break;
                    }
                    size_t want = (size_t)((total - offset) > VL_FS_CHUNK_BYTES ? VL_FS_CHUNK_BYTES : (total - offset));
                    size_t got_s = 0, got_d = 0;
                    while (got_s < want) {
                        ssize_t r = pread(sfd, bsrc + got_s, want - got_s, (off_t)(offset + got_s));
                        if (r > 0) got_s += (size_t)r;
                        else if (r == 0 || errno != EINTR) { ok = false; break; }
                    }
                    while (ok && got_d < want) {
                        ssize_t r = pread(dfd, bdst + got_d, want - got_d, (off_t)(offset + got_d));
                        if (r > 0) got_d += (size_t)r;
                        else if (r == 0 || errno != EINTR) { ok = false; break; }
                    }
                    if (!ok) break;
                    if (job->flags & VL_FS_FLAG_HASH) {
                        h = vl_fs_hash_chunk(h, bsrc, want);
                    }
                    if (memcmp(bsrc, bdst, want) != 0) {
                        changed_chunks++;
                        size_t pw = 0;
                        while (pw < want) {
                            ssize_t w = pwrite(dfd, bsrc + pw, want - pw, (off_t)(offset + pw));
                            if (w > 0) pw += (size_t)w;
                            else if (w < 0 && errno == EINTR) continue;
                            else { ok = false; break; }
                        }
                        if (!ok) break;
                    }
                    offset += want;
                    atomic_store_explicit(&g_vl_copy.done_bytes, offset, memory_order_release);
                    double dt_ms = vl_fs_now_ms() - t0;
                    if (dt_ms < 0.05) dt_ms = 0.05;
                    double mbs = ((double)offset / (1024.0 * 1024.0)) / (dt_ms / 1000.0);
                    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
                    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(dt_ms * 100.0), memory_order_relaxed);
                }

                free(bsrc_v);
                free(bdst_v);
                if (ok) {
                    double w_ms = vl_fs_now_ms() - t0;
                    atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(w_ms * 100.0), memory_order_relaxed);
                    if (changed_chunks > 0 && (job->flags & VL_FS_FLAG_FSYNC)) {
                        atomic_store_explicit(&g_vl_copy.state, VL_COPY_FLUSHING, memory_order_release);
                        (void)fsync(dfd);
                    }
                    close(sfd);
                    close(dfd);
                    double tot_ms = vl_fs_now_ms() - t0;
                    if (tot_ms < 0.05) tot_ms = 0.05;
                    double mbs = ((double)total / (1024.0 * 1024.0)) / (tot_ms / 1000.0);
                    atomic_store_explicit(&g_vl_copy.hash64, h, memory_order_relaxed);
                    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
                    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
                    char mbuf[128];
                    if (changed_chunks == 0) {
                        snprintf(mbuf, sizeof(mbuf), "Delta Skip (0 blocks written)");
                    } else {
                        snprintf(mbuf, sizeof(mbuf), "Delta Sync (%llu blk written)", (unsigned long long)changed_chunks);
                    }
                    vl_fs_set_strs(mbuf, "");
                    atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
                    return;
                }
            } else {
                free(bsrc_v);
                free(bdst_v);
            }
        }
        if (sfd >= 0) close(sfd);
        if (dfd >= 0) close(dfd);
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            vl_fs_set_strs("Canceled", "User canceled copy");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
            return;
        }
    }

    /* Tier 3: Dual-Thread Lock-Free 16x1MB Pipelined Ring Copy */
    int sfd = open(job->src, O_RDONLY);
    if (sfd < 0) {
        vl_fs_set_strs("Error", strerror(errno));
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        return;
    }
    #ifdef F_RDAHEAD
    (void)fcntl(sfd, F_RDAHEAD, 1);
    #endif

    bool nocache = false, do_prealloc = false;
    int dfd = vl_fs_open_dst_prealloc(dst_path, total, job->flags, &nocache, &do_prealloc);
    if (dfd < 0) {
        int e = errno;
        close(sfd);
        vl_fs_set_strs("Error", strerror(e));
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        return;
    }

    vl_fs_set_strs(nocache ? "Pipelined 16MB Ring + Direct I/O"
                           : (do_prealloc ? "Pipelined 16MB Ring + Prealloc" : "Pipelined 16MB Ring Stream"),
                   "");

    uint8_t *slots[VL_FS_RING_SLOTS] = {0};
    bool mem_ok = true;
    for (int i = 0; i < VL_FS_RING_SLOTS; i++) {
        void *p = NULL;
        if (posix_memalign(&p, 4096, VL_FS_CHUNK_BYTES) != 0 || !p) {
            mem_ok = false; break;
        }
        slots[i] = (uint8_t *)p;
    }
    if (!mem_ok) {
        for (int i = 0; i < VL_FS_RING_SLOTS; i++) free(slots[i]);
        close(sfd); close(dfd);
        unlink(dst_path);
        vl_fs_set_strs("Error", "Out of memory allocating 16MB ring");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        return;
    }

    uint64_t written_total = 0, final_hash = 14695981039346656037ULL;
    int rerr = 0;
    bool ring_ok = vl_fs_ring_transfer(sfd, dfd, slots, (job->flags & VL_FS_FLAG_HASH) != 0,
                                       14695981039346656037ULL, &nocache, 0, t0,
                                       &written_total, &final_hash, &rerr);
    for (int i = 0; i < VL_FS_RING_SLOTS; i++) free(slots[i]);
    close(sfd);

    if (!ring_ok) {
        close(dfd);
        unlink(dst_path);
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            vl_fs_set_strs("Canceled", "Copy canceled by user");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
        } else {
            vl_fs_set_strs("Error", strerror(rerr ? rerr : EIO));
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        }
        return;
    }

    double write_ms = vl_fs_now_ms() - t0;
    atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(write_ms * 100.0), memory_order_relaxed);
    atomic_store_explicit(&g_vl_copy.hash64, final_hash, memory_order_relaxed);

    if (job->flags & VL_FS_FLAG_FSYNC) {
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_FLUSHING, memory_order_release);
        if (fsync(dfd) != 0) {
            int e = errno;
            close(dfd);
            vl_fs_set_strs("Error", strerror(e));
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
            return;
        }
    }
    close(dfd);

    double tot_ms = vl_fs_now_ms() - t0;
    if (tot_ms < 0.05) tot_ms = 0.05;
    double mbs = ((double)written_total / (1024.0 * 1024.0)) / (tot_ms / 1000.0);
    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
    atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
}

#define VL_FS_FOLDER_MAX_WORKERS 8

typedef struct {
    char *rel;
    uint64_t size;
    mode_t mode;
    int parent_dir_idx;
    uint8_t kind; /* 0=file, 1=dir, 2=symlink */
    bool dir_is_new;
    bool needs_fsync;
} VlDirEntry;

typedef struct {
    VlDirEntry *items;
    size_t count;
    size_t cap;
} VlDirList;

static inline bool vl_fs_list_push(VlDirList *l, const char *rel, uint64_t size, mode_t mode,
                                   uint8_t kind, int parent_dir_idx, int *out_idx) {
    if (l->count >= l->cap) {
        size_t ncap = l->cap == 0 ? 256 : l->cap * 2;
        VlDirEntry *ni = (VlDirEntry *)realloc(l->items, ncap * sizeof(VlDirEntry));
        if (!ni) return false;
        l->items = ni;
        l->cap = ncap;
    }
    size_t rlen = strlen(rel);
    char *rcopy = (char *)malloc(rlen + 1);
    if (!rcopy) return false;
    memcpy(rcopy, rel, rlen + 1);
    int idx = (int)l->count;
    l->items[l->count++] = (VlDirEntry){
        .rel = rcopy,
        .size = size,
        .mode = mode,
        .parent_dir_idx = parent_dir_idx,
        .kind = kind,
        .dir_is_new = false,
        .needs_fsync = false
    };
    if (out_idx) *out_idx = idx;
    return true;
}

static inline void vl_fs_list_free(VlDirList *l) {
    for (size_t i = 0; i < l->count; i++) free(l->items[i].rel);
    free(l->items);
    l->items = NULL;
    l->count = 0;
    l->cap = 0;
}

static inline bool vl_fs_scan_tree(const char *root, const char *rel_prefix, int parent_idx,
                                   VlDirList *list, uint64_t *tot_bytes, uint64_t *tot_files, int depth) {
    if (depth > 64) return true;
    if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) return false;
    char cur_dir[2048];
    int dn = (rel_prefix && rel_prefix[0])
        ? snprintf(cur_dir, sizeof(cur_dir), "%s/%s", root, rel_prefix)
        : snprintf(cur_dir, sizeof(cur_dir), "%s", root);
    if (dn <= 0 || (size_t)dn >= sizeof(cur_dir)) return false;

    DIR *dp = opendir(cur_dir);
    if (!dp) return false;
    struct dirent *de;
    char rel[2048], full[2048];
    bool ok = true;
    while ((de = readdir(dp)) != NULL) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) { ok = false; break; }
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        int rn = (rel_prefix && rel_prefix[0])
            ? snprintf(rel, sizeof(rel), "%s/%s", rel_prefix, de->d_name)
            : snprintf(rel, sizeof(rel), "%s", de->d_name);
        int fn = snprintf(full, sizeof(full), "%s/%s", cur_dir, de->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(rel) || fn <= 0 || (size_t)fn >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            int dir_idx = -1;
            if (!vl_fs_list_push(list, rel, 0, st.st_mode, 1, parent_idx, &dir_idx) ||
                !vl_fs_scan_tree(root, rel, dir_idx, list, tot_bytes, tot_files, depth + 1)) {
                ok = false; break;
            }
        } else if (S_ISREG(st.st_mode)) {
            if (!vl_fs_list_push(list, rel, (uint64_t)st.st_size, st.st_mode, 0, parent_idx, NULL)) {
                ok = false; break;
            }
            *tot_bytes += (uint64_t)st.st_size;
            *tot_files += 1;
        } else if (S_ISLNK(st.st_mode)) {
            if (!vl_fs_list_push(list, rel, 0, st.st_mode, 2, parent_idx, NULL)) {
                ok = false; break;
            }
        }
    }
    closedir(dp);
    return ok;
}

typedef struct {
    const VlCopyJob *job;
    const char *src_clean;
    const char *dst_path;
    VlDirList *list;
    bool root_is_new;
    bool is_fat_fs;
    bool compute_hash;
    bool do_delta;
    uint64_t total_files;
    double t0;
    _Atomic size_t next_idx;
    _Atomic uint64_t files_done;
    _Atomic uint64_t files_skipped;
    _Atomic uint64_t files_written;
    _Atomic int err_code;
    double win_t_ms;
    uint64_t win_bytes;
    uint64_t win_files;
    uint64_t worker_hashes[VL_FS_FOLDER_MAX_WORKERS];
} VlFolderWorkCtx;

typedef struct {
    VlFolderWorkCtx *ctx;
    int wid;
} VlFolderWorkerArg;

static inline void vl_fs_folder_telemetry(VlFolderWorkCtx *ctx, bool force_check) {
    if (!force_check) return;
    if (pthread_mutex_trylock(&g_vl_copy.str_mu) != 0) return;
    double now = vl_fs_now_ms();
    double dt_win = now - ctx->win_t_ms;
    if (dt_win >= 200.0) {
        uint64_t cur_b = atomic_load_explicit(&g_vl_copy.done_bytes, memory_order_relaxed);
        uint64_t cur_f = atomic_load_explicit(&ctx->files_done, memory_order_relaxed);
        double db = (cur_b >= ctx->win_bytes) ? (double)(cur_b - ctx->win_bytes) : 0.0;
        double df = (cur_f >= ctx->win_files) ? (double)(cur_f - ctx->win_files) : 0.0;
        double inst_mbs = (db / (1024.0 * 1024.0)) / (dt_win / 1000.0);
        double fps = df / (dt_win / 1000.0);
        double tot_dt = now - ctx->t0;
        if (tot_dt < 0.05) tot_dt = 0.05;
        ctx->win_t_ms = now;
        ctx->win_bytes = cur_b;
        ctx->win_files = cur_f;
        atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(inst_mbs * 100.0), memory_order_relaxed);
        atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_dt * 100.0), memory_order_relaxed);
        snprintf(g_vl_copy.mode_str, sizeof(g_vl_copy.mode_str),
                 "Copying (%llu/%llu files · %.0f files/s)...",
                 (unsigned long long)cur_f, (unsigned long long)ctx->total_files, fps);
    }
    pthread_mutex_unlock(&g_vl_copy.str_mu);
}

static void *vl_fs_folder_worker(void *arg) {
    VlFolderWorkerArg *wa = (VlFolderWorkerArg *)arg;
    VlFolderWorkCtx *ctx = wa->ctx;
    int wid = wa->wid;
    VlDirList *list = ctx->list;
    const VlCopyJob *job = ctx->job;

    void *scratch_v = NULL;
    void *delta_v = NULL;
    if (posix_memalign(&scratch_v, 4096, VL_FS_CHUNK_BYTES) != 0 || !scratch_v) {
        free(scratch_v);
        int expected = 0;
        atomic_compare_exchange_strong(&ctx->err_code, &expected, ENOMEM);
        return NULL;
    }
    if (ctx->do_delta) {
        if (posix_memalign(&delta_v, 4096, VL_FS_CHUNK_BYTES) != 0 || !delta_v) {
            free(scratch_v);
            free(delta_v);
            int expected = 0;
            atomic_compare_exchange_strong(&ctx->err_code, &expected, ENOMEM);
            return NULL;
        }
    }
    uint8_t *scratch = (uint8_t *)scratch_v;
    uint8_t *delta_dst = (uint8_t *)delta_v;
    uint64_t local_hash = 14695981039346656037ULL;
    bool req_nocache = (job->flags & VL_FS_FLAG_NOCACHE) != 0;

    char full_src[2048], full_dst[2048];
    for (;;) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) break;
        if (atomic_load_explicit(&ctx->err_code, memory_order_relaxed) != 0) break;

        size_t i = atomic_fetch_add_explicit(&ctx->next_idx, 1, memory_order_relaxed);
        if (i >= list->count) break;

        VlDirEntry *e = &list->items[i];
        if (e->kind == 1) continue;

        int sn = snprintf(full_src, sizeof(full_src), "%s/%s", ctx->src_clean, e->rel);
        int dn = snprintf(full_dst, sizeof(full_dst), "%s/%s", ctx->dst_path, e->rel);
        if (sn <= 0 || (size_t)sn >= sizeof(full_src) || dn <= 0 || (size_t)dn >= sizeof(full_dst)) {
            int expected = 0;
            atomic_compare_exchange_strong(&ctx->err_code, &expected, ENAMETOOLONG);
            break;
        }

        if (e->kind == 2) {
            char lbuf[1024];
            ssize_t ln = readlink(full_src, lbuf, sizeof(lbuf) - 1);
            if (ln >= 0) {
                lbuf[ln] = '\0';
                unlink(full_dst);
                if (symlink(lbuf, full_dst) != 0 &&
                    errno != ENOTSUP && errno != EPERM && errno != EACCES) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, errno ? errno : EIO);
                    break;
                }
            }
            continue;
        }

        bool parent_new = (e->parent_dir_idx < 0) ? ctx->root_is_new : list->items[e->parent_dir_idx].dir_is_new;
        bool delta_handled = false;

        if (ctx->do_delta && !parent_new) {
            struct stat dst_st;
            if (stat(full_dst, &dst_st) == 0 && S_ISREG(dst_st.st_mode) && (uint64_t)dst_st.st_size == e->size) {
                if (e->size == 0) {
                    delta_handled = true;
                    atomic_fetch_add_explicit(&ctx->files_skipped, 1, memory_order_relaxed);
                } else {
                    int sfd = open(full_src, O_RDONLY);
                    int dfd = open(full_dst, O_RDWR);
                    if (sfd >= 0 && dfd >= 0) {
                        delta_handled = true;
                        #ifdef F_RDAHEAD
                        if (e->size > VL_FS_CHUNK_BYTES) {
                            (void)fcntl(sfd, F_RDAHEAD, 1);
                            (void)fcntl(dfd, F_RDAHEAD, 1);
                        }
                        #endif
                        uint64_t off = 0, changed_chunks = 0;
                        bool f_ok = true;
                        int f_err = 0;
                        while (off < e->size) {
                            if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) { f_ok = false; break; }
                            size_t want = (size_t)((e->size - off) > VL_FS_CHUNK_BYTES ? VL_FS_CHUNK_BYTES : (e->size - off));
                            size_t gs = 0, gd = 0;
                            while (gs < want) {
                                ssize_t r = pread(sfd, scratch + gs, want - gs, (off_t)(off + gs));
                                if (r > 0) gs += (size_t)r;
                                else if (r == 0 || errno != EINTR) { f_ok = false; f_err = errno ? errno : EIO; break; }
                            }
                            while (f_ok && gd < want) {
                                ssize_t r = pread(dfd, delta_dst + gd, want - gd, (off_t)(off + gd));
                                if (r > 0) gd += (size_t)r;
                                else if (r == 0 || errno != EINTR) { f_ok = false; f_err = errno ? errno : EIO; break; }
                            }
                            if (!f_ok) break;
                            if (ctx->compute_hash) local_hash = vl_fs_hash_chunk(local_hash, scratch, want);
                            if (memcmp(scratch, delta_dst, want) != 0) {
                                changed_chunks++;
                                size_t pw = 0;
                                while (pw < want) {
                                    ssize_t w = pwrite(dfd, scratch + pw, want - pw, (off_t)(off + pw));
                                    if (w > 0) pw += (size_t)w;
                                    else if (w < 0 && errno == EINTR) continue;
                                    else { f_ok = false; f_err = errno ? errno : EIO; break; }
                                }
                                if (!f_ok) break;
                            }
                            off += want;
                            atomic_fetch_add_explicit(&g_vl_copy.done_bytes, want, memory_order_relaxed);
                            if (e->size > VL_FS_CHUNK_BYTES) vl_fs_folder_telemetry(ctx, true);
                        }
                        close(sfd);
                        close(dfd);
                        if (!f_ok) {
                            int expected = 0;
                            atomic_compare_exchange_strong(&ctx->err_code, &expected, f_err ? f_err : EIO);
                            break;
                        }
                        if (changed_chunks == 0) {
                            atomic_fetch_add_explicit(&ctx->files_skipped, 1, memory_order_relaxed);
                        } else {
                            e->needs_fsync = true;
                            atomic_fetch_add_explicit(&ctx->files_written, 1, memory_order_relaxed);
                        }
                    } else {
                        if (sfd >= 0) close(sfd);
                        if (dfd >= 0) close(dfd);
                    }
                }
            }
        }

        if (!delta_handled) {
            if (e->size == 0) {
                int dfd = open(full_dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (dfd < 0) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, errno ? errno : EIO);
                    break;
                }
                close(dfd);
                e->needs_fsync = true;
                atomic_fetch_add_explicit(&ctx->files_written, 1, memory_order_relaxed);
            } else if (e->size <= VL_FS_CHUNK_BYTES) {
                /* Read source completely before opening destination so write-only fd closes cleanly */
                int sfd = open(full_src, O_RDONLY);
                if (sfd < 0) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, errno ? errno : EIO);
                    break;
                }
                size_t got = 0;
                bool f_ok = true;
                int f_err = 0;
                while (got < (size_t)e->size) {
                    if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) { f_ok = false; break; }
                    ssize_t r = read(sfd, scratch + got, (size_t)e->size - got);
                    if (r > 0) got += (size_t)r;
                    else if (r == 0) break;
                    else if (errno != EINTR) { f_ok = false; f_err = errno ? errno : EIO; break; }
                }
                close(sfd);
                if (!f_ok) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, f_err ? f_err : EIO);
                    break;
                }
                if (ctx->compute_hash && got > 0) {
                    local_hash = vl_fs_hash_chunk(local_hash, scratch, got);
                }
                int dfd = open(full_dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (dfd < 0) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, errno ? errno : EIO);
                    break;
                }
                bool nocache = req_nocache;
                #if defined(__APPLE__) && defined(F_NOCACHE)
                if (nocache && fcntl(dfd, F_NOCACHE, 1) == -1) nocache = false;
                #else
                nocache = false;
                #endif
                if (got > 0 && !vl_fs_write_all(dfd, scratch, got, &nocache)) {
                    f_ok = false;
                    f_err = errno ? errno : EIO;
                }
                close(dfd);
                if (!f_ok) {
                    unlink(full_dst);
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, f_err ? f_err : EIO);
                    break;
                }
                atomic_fetch_add_explicit(&g_vl_copy.done_bytes, e->size, memory_order_relaxed);
                e->needs_fsync = true;
                atomic_fetch_add_explicit(&ctx->files_written, 1, memory_order_relaxed);
            } else {
                int sfd = open(full_src, O_RDONLY);
                if (sfd < 0) {
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, errno ? errno : EIO);
                    break;
                }
                #ifdef F_RDAHEAD
                (void)fcntl(sfd, F_RDAHEAD, 1);
                #endif
                int dfd = open(full_dst, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (dfd < 0) {
                    int e_no = errno;
                    close(sfd);
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, e_no ? e_no : EIO);
                    break;
                }
                #if defined(__APPLE__) && defined(F_PREALLOCATE)
                if (!ctx->is_fat_fs) {
                    fstore_t fstore = {
                        .fst_flags = F_ALLOCATECONTIG | F_ALLOCATEALL,
                        .fst_posmode = F_PEOFPOSMODE,
                        .fst_offset = 0,
                        .fst_length = (off_t)e->size,
                        .fst_bytesalloc = 0
                    };
                    if (fcntl(dfd, F_PREALLOCATE, &fstore) == -1) {
                        fstore.fst_flags = F_ALLOCATEALL;
                        (void)fcntl(dfd, F_PREALLOCATE, &fstore);
                    }
                }
                #endif
                bool nocache = req_nocache;
                #if defined(__APPLE__) && defined(F_NOCACHE)
                if (nocache && fcntl(dfd, F_NOCACHE, 1) == -1) nocache = false;
                #else
                nocache = false;
                #endif
                bool f_ok = true;
                int f_err = 0;
                for (;;) {
                    if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) { f_ok = false; break; }
                    size_t got = 0;
                    while (got < VL_FS_CHUNK_BYTES) {
                        ssize_t r = read(sfd, scratch + got, VL_FS_CHUNK_BYTES - got);
                        if (r > 0) got += (size_t)r;
                        else if (r == 0) break;
                        else if (errno != EINTR) { f_ok = false; f_err = errno ? errno : EIO; break; }
                    }
                    if (!f_ok || got == 0) break;
                    if (ctx->compute_hash) local_hash = vl_fs_hash_chunk(local_hash, scratch, got);
                    if (!vl_fs_write_all(dfd, scratch, got, &nocache)) {
                        f_ok = false;
                        f_err = errno ? errno : EIO;
                        break;
                    }
                    atomic_fetch_add_explicit(&g_vl_copy.done_bytes, (uint64_t)got, memory_order_relaxed);
                    vl_fs_folder_telemetry(ctx, true);
                }
                close(sfd);
                close(dfd);
                if (!f_ok) {
                    unlink(full_dst);
                    int expected = 0;
                    atomic_compare_exchange_strong(&ctx->err_code, &expected, f_err ? f_err : EIO);
                    break;
                }
                e->needs_fsync = true;
                atomic_fetch_add_explicit(&ctx->files_written, 1, memory_order_relaxed);
            }
        }

        uint64_t fdone = atomic_fetch_add_explicit(&ctx->files_done, 1, memory_order_relaxed) + 1;
        vl_fs_folder_telemetry(ctx, (fdone & 15u) == 0 || fdone == ctx->total_files);
    }

    ctx->worker_hashes[wid] = local_hash;
    free(scratch_v);
    free(delta_v);
    return NULL;
}

static inline void vl_fs_run_folder_copy(const VlCopyJob *job, const char *dst_path, double t0) {
    vl_fs_set_strs("Scanning folder...", "");
    VlDirList list = {0};
    uint64_t total_bytes = 0, total_files = 0;
    char src_clean[512];
    snprintf(src_clean, sizeof(src_clean), "%s", job->src);
    vl_fs_trim_slashes(src_clean);

    if (!vl_fs_scan_tree(src_clean, "", -1, &list, &total_bytes, &total_files, 0)) {
        vl_fs_list_free(&list);
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            vl_fs_set_strs("Canceled", "Copy canceled by user");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
        } else {
            vl_fs_set_strs("Error", "Failed scanning source folder");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        }
        return;
    }

    atomic_store_explicit(&g_vl_copy.total_bytes, total_bytes, memory_order_release);

    bool root_is_new = false;
    if (mkdir(dst_path, 0755) == 0) {
        root_is_new = true;
    } else if (errno != EEXIST) {
        int e = errno;
        vl_fs_list_free(&list);
        vl_fs_set_strs("Error", strerror(e));
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        return;
    }

    bool is_fat_fs = false;
    #if defined(__APPLE__)
    struct statfs sfs;
    if (statfs(dst_path, &sfs) == 0) {
        if (strcmp(sfs.f_fstypename, "msdos") == 0 ||
            strcmp(sfs.f_fstypename, "exfat") == 0) {
            is_fat_fs = true;
        }
    }
    #endif

    /* Pass 1: Create all subdirectories sequentially in parent-first order */
    char full_dst[2048];
    for (size_t i = 0; i < list.count; i++) {
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            vl_fs_list_free(&list);
            vl_fs_set_strs("Canceled", "Copy canceled by user");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
            return;
        }
        VlDirEntry *e = &list.items[i];
        if (e->kind != 1) continue;
        int dn = snprintf(full_dst, sizeof(full_dst), "%s/%s", dst_path, e->rel);
        if (dn <= 0 || (size_t)dn >= sizeof(full_dst)) {
            vl_fs_list_free(&list);
            vl_fs_set_strs("Error", strerror(ENAMETOOLONG));
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
            return;
        }
        if (mkdir(full_dst, 0755) == 0) {
            e->dir_is_new = true;
        } else if (errno == EEXIST) {
            e->dir_is_new = false;
        } else {
            int err = errno;
            vl_fs_list_free(&list);
            vl_fs_set_strs("Error", strerror(err));
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
            return;
        }
    }

    /* Pass 2: Parallel Worker Pool */
    int nworkers = is_fat_fs ? 4 : 8;
    if (total_files <= 1) nworkers = 1;
    else if ((uint64_t)nworkers > total_files) nworkers = (int)total_files;

    VlFolderWorkCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.job = job;
    ctx.src_clean = src_clean;
    ctx.dst_path = dst_path;
    ctx.list = &list;
    ctx.root_is_new = root_is_new;
    ctx.is_fat_fs = is_fat_fs;
    ctx.compute_hash = (job->flags & VL_FS_FLAG_HASH) != 0;
    ctx.do_delta = (job->flags & VL_FS_FLAG_DELTA) != 0;
    ctx.total_files = total_files;
    ctx.t0 = t0;
    ctx.win_t_ms = vl_fs_now_ms();

    {
        char init_m[128];
        snprintf(init_m, sizeof(init_m), "Copying %llu files (%dx workers)...",
                 (unsigned long long)total_files, nworkers);
        vl_fs_set_strs(init_m, "");
    }

    pthread_t ths[VL_FS_FOLDER_MAX_WORKERS];
    VlFolderWorkerArg wargs[VL_FS_FOLDER_MAX_WORKERS];
    int spawned = 0;
    for (int w = 0; w < nworkers; w++) {
        wargs[w] = (VlFolderWorkerArg){ .ctx = &ctx, .wid = w };
        if (pthread_create(&ths[w], NULL, vl_fs_folder_worker, &wargs[w]) == 0) {
            spawned++;
        } else {
            int expected = 0;
            atomic_compare_exchange_strong(&ctx.err_code, &expected, errno ? errno : EAGAIN);
            break;
        }
    }
    for (int w = 0; w < spawned; w++) {
        pthread_join(ths[w], NULL);
    }

    int err_code = atomic_load_explicit(&ctx.err_code, memory_order_acquire);
    if (err_code != 0 || atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
        vl_fs_list_free(&list);
        if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
            vl_fs_set_strs("Canceled", "Copy canceled by user");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
        } else {
            vl_fs_set_strs("Error", strerror(err_code ? err_code : EIO));
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        }
        return;
    }

    uint64_t files_written = atomic_load_explicit(&ctx.files_written, memory_order_acquire);
    uint64_t files_skipped = atomic_load_explicit(&ctx.files_skipped, memory_order_acquire);
    uint64_t running_hash = 14695981039346656037ULL;
    for (int w = 0; w < spawned; w++) {
        running_hash ^= ctx.worker_hashes[w];
        running_hash *= 1099511628211ULL;
    }

    double write_ms = vl_fs_now_ms() - t0;
    atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(write_ms * 100.0), memory_order_relaxed);
    atomic_store_explicit(&g_vl_copy.hash64, running_hash, memory_order_relaxed);

    /* Pass 3: Durable Flush */
    if ((job->flags & VL_FS_FLAG_FSYNC) && files_written > 0) {
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_FLUSHING, memory_order_release);
        vl_fs_set_strs("Flushing to disk (fsync)...", "");
        if (files_written <= 64) {
            for (size_t i = 0; i < list.count; i++) {
                if (atomic_load_explicit(&g_vl_copy.cancel_req, memory_order_acquire)) {
                    vl_fs_list_free(&list);
                    vl_fs_set_strs("Canceled", "Copy canceled during flush");
                    atomic_store_explicit(&g_vl_copy.state, VL_COPY_CANCELED, memory_order_release);
                    return;
                }
                if (list.items[i].kind == 0 && list.items[i].needs_fsync) {
                    int dn = snprintf(full_dst, sizeof(full_dst), "%s/%s", dst_path, list.items[i].rel);
                    if (dn > 0 && (size_t)dn < sizeof(full_dst)) {
                        int fd = open(full_dst, O_RDONLY);
                        if (fd >= 0) { (void)fsync(fd); close(fd); }
                    }
                }
            }
        } else {
            sync();
        }
    }

    double tot_ms = vl_fs_now_ms() - t0;
    if (tot_ms < 0.05) tot_ms = 0.05;
    double mbs = ((double)total_bytes / (1024.0 * 1024.0)) / (tot_ms / 1000.0);
    atomic_store_explicit(&g_vl_copy.done_bytes, total_bytes, memory_order_release);
    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);

    char mbuf[128];
    if (files_written == 0 && files_skipped > 0) {
        snprintf(mbuf, sizeof(mbuf), "Folder Delta Skip (%llu files)", (unsigned long long)files_skipped);
    } else if (files_skipped > 0) {
        snprintf(mbuf, sizeof(mbuf), "Folder Delta (%llu updated, %llu skipped)",
                 (unsigned long long)files_written, (unsigned long long)files_skipped);
    } else {
        snprintf(mbuf, sizeof(mbuf), "Folder Parallel %dx (%llu files)", nworkers, (unsigned long long)total_files);
    }
    vl_fs_set_strs(mbuf, "");
    vl_fs_list_free(&list);
    atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
}

static void *vl_fs_worker_thread(void *arg) {
    VlCopyJob *job = (VlCopyJob *)arg;
    double t0 = vl_fs_now_ms();

    struct stat src_st;
    if (stat(job->src, &src_st) != 0 || (!S_ISREG(src_st.st_mode) && !S_ISDIR(src_st.st_mode))) {
        vl_fs_set_strs("Error", "Source not found (must be a file or folder)");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        free(job);
        return NULL;
    }
    bool is_dir = S_ISDIR(src_st.st_mode);
    if (is_dir && vl_fs_dst_inside_src(job->src, job->dst_dir)) {
        vl_fs_set_strs("Error", "Destination cannot be inside source folder");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        free(job);
        return NULL;
    }
    if (!vl_fs_ensure_dir_p(job->dst_dir)) {
        vl_fs_set_strs("Error", "Cannot create destination folder");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        free(job);
        return NULL;
    }

    char dst_path[1024];
    if (!vl_fs_join_dest(job->src, job->dst_dir, dst_path, sizeof(dst_path))) {
        vl_fs_set_strs("Error", "Invalid destination path");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        free(job);
        return NULL;
    }

    uint64_t total = is_dir ? 0 : (uint64_t)src_st.st_size;
    atomic_store_explicit(&g_vl_copy.total_bytes, total, memory_order_release);
    atomic_store_explicit(&g_vl_copy.done_bytes, 0, memory_order_release);

    if (job->is_bench_cp) {
        vl_fs_set_strs(is_dir ? "Baseline /bin/cp -R + fsync" : "Baseline /bin/cp + fsync", "");
        if (is_dir) {
            uint64_t fcnt = 0;
            vl_fs_dir_stats(job->src, &total, &fcnt, 0);
            atomic_store_explicit(&g_vl_copy.total_bytes, total, memory_order_release);
            struct stat ex;
            if (lstat(dst_path, &ex) == 0) {
                if (S_ISDIR(ex.st_mode)) vl_fs_rm_rf(dst_path, 0);
                else unlink(dst_path);
            }
        } else {
            unlink(dst_path);
        }
        #if defined(__APPLE__) && (!defined(TARGET_OS_IPHONE) || !TARGET_OS_IPHONE)
        pid_t pid = 0;
        const char *cp_argv_f[] = { "/bin/cp", job->src, dst_path, NULL };
        const char *cp_argv_d[] = { "/bin/cp", "-R", job->src, dst_path, NULL };
        const char *const *cp_argv = is_dir ? cp_argv_d : cp_argv_f;
        int rc = posix_spawn(&pid, "/bin/cp", NULL, NULL, (char *const *)cp_argv, environ);
        int status = 1;
        if (rc == 0) {
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
        if (rc == 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            double w_ms = vl_fs_now_ms() - t0;
            atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(w_ms * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.done_bytes, total, memory_order_release);
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_FLUSHING, memory_order_release);
            if (is_dir) {
                vl_fs_fsync_tree(dst_path, 0);
            } else {
                int fd = open(dst_path, O_RDONLY);
                if (fd >= 0) { (void)fsync(fd); close(fd); }
            }
            double tot_ms = vl_fs_now_ms() - t0;
            if (tot_ms < 0.05) tot_ms = 0.05;
            double mbs = ((double)total / (1024.0 * 1024.0)) / (tot_ms / 1000.0);
            atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
        } else {
            vl_fs_set_strs("Error", is_dir ? "/bin/cp -R failed" : "/bin/cp failed");
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        }
        #else
        vl_fs_set_strs("Error", "/bin/cp benchmark unsupported on target");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        #endif
        free(job);
        return NULL;
    }

    /* Tier 1: Same-volume APFS CoW Clone (O(1)) for files & folders */
    #if defined(__APPLE__)
    struct stat dir_st;
    if (stat(job->dst_dir, &dir_st) == 0 && dir_st.st_dev == src_st.st_dev) {
        if (is_dir) {
            struct stat ex;
            if (lstat(dst_path, &ex) == 0) {
                if (S_ISDIR(ex.st_mode)) vl_fs_rm_rf(dst_path, 0);
                else unlink(dst_path);
            }
        } else {
            unlink(dst_path);
        }
        double t_clone = vl_fs_now_ms();
        if (clonefile(job->src, dst_path, 0) == 0) {
            double tot_ms = vl_fs_now_ms() - t_clone;
            if (tot_ms < 0.01) tot_ms = 0.01;
            uint64_t fcnt = 0;
            if (is_dir) vl_fs_dir_stats(job->src, &total, &fcnt, 0);
            double mbs = total > 0 ? (((double)total / (1024.0 * 1024.0)) / (tot_ms / 1000.0)) : 0.0;
            atomic_store_explicit(&g_vl_copy.total_bytes, total, memory_order_release);
            atomic_store_explicit(&g_vl_copy.done_bytes, total, memory_order_release);
            atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
            atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs > 40000000.0 ? 4000000000.0 : mbs * 100.0), memory_order_relaxed);
            if (is_dir) {
                char mbuf[128];
                snprintf(mbuf, sizeof(mbuf), "APFS Folder Clone (%llu files, O(1))", (unsigned long long)fcnt);
                vl_fs_set_strs(mbuf, "");
            } else {
                vl_fs_set_strs("APFS CoW Clone (O(1))", "");
            }
            atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
            free(job);
            return NULL;
        }
    }
    #endif

    if (is_dir) {
        vl_fs_run_folder_copy(job, dst_path, t0);
    } else {
        vl_fs_run_delta_or_ring(job, dst_path, &src_st, t0);
    }
    free(job);
    return NULL;
}

static inline int vl_fs_launch_job(vl_str src, vl_str dst_dir, int flags, bool is_bench_cp) {
    int st = atomic_load_explicit(&g_vl_copy.state, memory_order_acquire);
    if (st == VL_COPY_COPYING || st == VL_COPY_FLUSHING) return 0;

    VlCopyJob *job = (VlCopyJob *)calloc(1, sizeof(VlCopyJob));
    if (!job) return 0;
    snprintf(job->src, sizeof(job->src), "%s", src.s);
    snprintf(job->dst_dir, sizeof(job->dst_dir), "%s", dst_dir.s);
    job->flags = flags;
    job->is_bench_cp = is_bench_cp;

    atomic_store_explicit(&g_vl_copy.cancel_req, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.done_bytes, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.total_bytes, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.hash64, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.write_ms_x100, 0, memory_order_release);
    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, 0, memory_order_release);
    vl_fs_set_strs(is_bench_cp ? "Starting /bin/cp..." : "Starting Engine...", "");
    atomic_store_explicit(&g_vl_copy.state, VL_COPY_COPYING, memory_order_release);

    /* Tier 1 Synchronous Fast Path: Same-volume APFS CoW Clone (O(1), sub-ms) */
    #if defined(__APPLE__)
    if (!is_bench_cp) {
        double t0 = vl_fs_now_ms();
        struct stat src_st;
        if (stat(src.s, &src_st) == 0 && S_ISREG(src_st.st_mode) &&
            vl_fs_ensure_dir_p(dst_dir.s)) {
            struct stat dir_st;
            char dst_path[1024];
            if (stat(dst_dir.s, &dir_st) == 0 && dir_st.st_dev == src_st.st_dev &&
                vl_fs_join_dest(src.s, dst_dir.s, dst_path, sizeof(dst_path))) {
                unlink(dst_path);
                if (clonefile(src.s, dst_path, 0) == 0) {
                    double tot_ms = vl_fs_now_ms() - t0;
                    if (tot_ms < 0.01) tot_ms = 0.01;
                    uint64_t total = (uint64_t)src_st.st_size;
                    double mbs = ((double)total / (1024.0 * 1024.0)) / (tot_ms / 1000.0);
                    atomic_store_explicit(&g_vl_copy.total_bytes, total, memory_order_release);
                    atomic_store_explicit(&g_vl_copy.done_bytes, total, memory_order_release);
                    atomic_store_explicit(&g_vl_copy.write_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
                    atomic_store_explicit(&g_vl_copy.elapsed_ms_x100, (uint32_t)(tot_ms * 100.0), memory_order_relaxed);
                    atomic_store_explicit(&g_vl_copy.speed_mbs_x100, (uint32_t)(mbs > 40000000.0 ? 4000000000.0 : mbs * 100.0), memory_order_relaxed);
                    vl_fs_set_strs("APFS CoW Clone (O(1))", "");
                    atomic_store_explicit(&g_vl_copy.state, VL_COPY_DONE, memory_order_release);
                    free(job);
                    return 1;
                }
            }
        }
    }
    #endif

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_t th;
    int rc = pthread_create(&th, &attr, vl_fs_worker_thread, job);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(job);
        vl_fs_set_strs("Error", "Thread launch failed");
        atomic_store_explicit(&g_vl_copy.state, VL_COPY_ERROR, memory_order_release);
        return 0;
    }
    return 1;
}

static inline int vl_fs_copy_start(vl_str src, vl_str dst_dir, int flags) {
    return vl_fs_launch_job(src, dst_dir, flags, false);
}

static inline int vl_fs_bench_cp(vl_str src, vl_str dst_dir) {
    return vl_fs_launch_job(src, dst_dir, VL_FS_FLAG_FSYNC, true);
}

static inline void vl_fs_copy_cancel(void) {
    atomic_store_explicit(&g_vl_copy.cancel_req, 1, memory_order_release);
}

static inline int vl_fs_copy_state(void) {
    return atomic_load_explicit(&g_vl_copy.state, memory_order_acquire);
}

static inline float vl_fs_copy_progress(void) {
    uint64_t tot = atomic_load_explicit(&g_vl_copy.total_bytes, memory_order_acquire);
    uint64_t dn = atomic_load_explicit(&g_vl_copy.done_bytes, memory_order_acquire);
    if (tot == 0) return 0.0f;
    float p = (float)((double)dn * 100.0 / (double)tot);
    return p > 100.0f ? 100.0f : p;
}

static inline float vl_fs_copy_speed_mbs(void) {
    return (float)atomic_load_explicit(&g_vl_copy.speed_mbs_x100, memory_order_acquire) / 100.0f;
}

static inline float vl_fs_copy_elapsed_ms(void) {
    return (float)atomic_load_explicit(&g_vl_copy.elapsed_ms_x100, memory_order_acquire) / 100.0f;
}

static inline float vl_fs_copy_write_ms(void) {
    return (float)atomic_load_explicit(&g_vl_copy.write_ms_x100, memory_order_acquire) / 100.0f;
}

static inline float vl_fs_copy_done_mb(void) {
    return (float)((double)atomic_load_explicit(&g_vl_copy.done_bytes, memory_order_acquire) / (1024.0 * 1024.0));
}

static inline float vl_fs_copy_total_mb(void) {
    return (float)((double)atomic_load_explicit(&g_vl_copy.total_bytes, memory_order_acquire) / (1024.0 * 1024.0));
}

static inline vl_str vl_fs_copy_mode(void) {
    vl_str out = {0};
    pthread_mutex_lock(&g_vl_copy.str_mu);
    snprintf(out.s, sizeof(out.s), "%s", g_vl_copy.mode_str);
    pthread_mutex_unlock(&g_vl_copy.str_mu);
    return out;
}

static inline vl_str vl_fs_copy_error(void) {
    vl_str out = {0};
    pthread_mutex_lock(&g_vl_copy.str_mu);
    snprintf(out.s, sizeof(out.s), "%s", g_vl_copy.err_str);
    pthread_mutex_unlock(&g_vl_copy.str_mu);
    return out;
}

static inline float vl_fs_file_size_mb(vl_str path) {
    struct stat st;
    if (!path.s[0] || stat(path.s, &st) != 0) return -1.0f;
    if (S_ISREG(st.st_mode)) return (float)((double)st.st_size / (1024.0 * 1024.0));
    if (S_ISDIR(st.st_mode)) {
        static char c_path[512] = "";
        static time_t c_mtime = 0;
        static float c_mb = -1.0f;
        pthread_mutex_lock(&g_vl_copy.str_mu);
        if (strcmp(c_path, path.s) == 0 && c_mtime == st.st_mtime && c_mb >= 0.0f) {
            float hit = c_mb;
            pthread_mutex_unlock(&g_vl_copy.str_mu);
            return hit;
        }
        pthread_mutex_unlock(&g_vl_copy.str_mu);

        uint64_t bytes = 0, files = 0;
        vl_fs_dir_stats(path.s, &bytes, &files, 0);
        float mb = (float)((double)bytes / (1024.0 * 1024.0));

        pthread_mutex_lock(&g_vl_copy.str_mu);
        snprintf(c_path, sizeof(c_path), "%s", path.s);
        c_mtime = st.st_mtime;
        c_mb = mb;
        pthread_mutex_unlock(&g_vl_copy.str_mu);
        return mb;
    }
    return -1.0f;
}

#else

static inline int vl_fs_copy_start(vl_str src, vl_str dst_dir, int flags) { (void)src; (void)dst_dir; (void)flags; return 0; }
static inline int vl_fs_bench_cp(vl_str src, vl_str dst_dir) { (void)src; (void)dst_dir; return 0; }
static inline void vl_fs_copy_cancel(void) {}
static inline int vl_fs_copy_state(void) { return VL_COPY_IDLE; }
static inline float vl_fs_copy_progress(void) { return 0.0f; }
static inline float vl_fs_copy_speed_mbs(void) { return 0.0f; }
static inline float vl_fs_copy_elapsed_ms(void) { return 0.0f; }
static inline float vl_fs_copy_write_ms(void) { return 0.0f; }
static inline float vl_fs_copy_done_mb(void) { return 0.0f; }
static inline float vl_fs_copy_total_mb(void) { return 0.0f; }
static inline vl_str vl_fs_copy_mode(void) { return vl_str_from("Idle"); }
static inline vl_str vl_fs_copy_error(void) { return vl_str_from(""); }
static inline float vl_fs_file_size_mb(vl_str path) { (void)path; return -1.0f; }

#endif /* __APPLE__ || __unix__ */

static inline vl_str vl_fs_pick_file(void) {
    return g_vl_hooks.pick_file ? g_vl_hooks.pick_file() : vl_str_from("");
}
static inline vl_str vl_fs_pick_folder(void) {
    return g_vl_hooks.pick_folder ? g_vl_hooks.pick_folder() : vl_str_from("");
}
static inline void vl_fs_open_in_finder(vl_str path) {
    if (g_vl_hooks.open_in_finder) g_vl_hooks.open_in_finder(path);
}
static inline vl_str vl_fs_drop_path(void) {
    return g_vl_hooks.take_drop_path ? g_vl_hooks.take_drop_path() : vl_str_from("");
}

#endif /* VL_FS_H */
