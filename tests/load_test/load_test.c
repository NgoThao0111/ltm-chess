// Load test (kiểm thử chịu tải) cho server cờ caro.
//
// Mỗi "client ảo" là một thread có socket TCP riêng, nói đúng giao thức trong
// PROTOCOL.md, gửi lệnh tới server THẬT đang chạy và đo thời gian phản hồi.
//
// Biên dịch:
//   gcc -Wall -O2 tests/load_test/load_test.c -o tests/load_test/load_test -pthread
//
// Chạy (server phải đang chạy sẵn):
//   ./tests/load_test/load_test -s capacity -n 150
//   ./tests/load_test/load_test -s list     -n 100 -k 50
//   ./tests/load_test/load_test -s game     -n 100 -r 2
//   ./tests/load_test/load_test -s churn    -n 50  -k 20
// Xem ./tests/load_test/load_test -h để biết thêm tuỳ chọn.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdarg.h>
#include <time.h>
#include <poll.h>
#include <getopt.h>
#include <pthread.h>
#include <stdatomic.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#define BOARD 10
#define LINE_MAX_LEN 2048
#define SERVER_MAX_CLIENTS 100      // phải khớp với MAX_CLIENTS trong server.c

// ===================================================================
// Cấu hình
// ===================================================================

static const char *host = "127.0.0.1";
static int port = 8080;
static int n_clients = 100;
static int iterations = 20;         // số lệnh LIST mỗi client (list) / số vòng (churn)
static int rounds = 1;              // số ván mỗi cặp (game)
static int timeout_ms = 10000;      // chờ phản hồi quá lâu thì tính là lỗi
static int hold_ms = 1000;          // capacity: giữ kết nối bao lâu
static const char *scenario = "list";
static char prefix[16];             // tiền tố username, khác nhau giữa các lần chạy

// ===================================================================
// Thống kê: mỗi loại lệnh có một mảng mẫu độ trễ (micro giây)
// ===================================================================

enum { OP_CONNECT, OP_REGISTER, OP_LOGIN, OP_LIST, OP_CHALLENGE, OP_ACCEPT,
       OP_MOVE, OP_LOGOUT, OP_QUIT, OP_MATCH, OP_COUNT };
static const char *op_name[OP_COUNT] = {
    "CONNECT", "REGISTER", "LOGIN", "LIST", "CHALLENGE", "ACCEPT",
    "MOVE", "LOGOUT", "QUIT", "MATCH(ván)"
};

typedef struct {
    long *v;
    size_t n, cap;
    long errors;
} Samples;

static Samples stats[OP_COUNT];
static pthread_mutex_t stats_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_long total_errors;
static atomic_int printed_errors;

static long now_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000L + t.tv_nsec / 1000;
}

// Mỗi thread ghi vào bộ đệm riêng rồi gộp một lần ở cuối để không tranh khoá
typedef struct { Samples s[OP_COUNT]; } LocalStats;

static void add_sample(LocalStats *ls, int op, long us) {
    Samples *s = &ls->s[op];
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 64;
        s->v = realloc(s->v, s->cap * sizeof(long));
    }
    s->v[s->n++] = us;
}

static void merge_stats(LocalStats *ls) {
    pthread_mutex_lock(&stats_lock);
    for (int op = 0; op < OP_COUNT; op++) {
        Samples *d = &stats[op], *s = &ls->s[op];
        if (d->n + s->n > d->cap) {
            d->cap = d->n + s->n;
            d->v = realloc(d->v, d->cap * sizeof(long));
        }
        if (s->n) memcpy(d->v + d->n, s->v, s->n * sizeof(long));
        d->n += s->n;
        d->errors += s->errors;
        free(s->v);
    }
    pthread_mutex_unlock(&stats_lock);
}

static void fail(LocalStats *ls, int op, int id, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));
static void fail(LocalStats *ls, int op, int id, const char *fmt, ...) {
    ls->s[op].errors++;
    atomic_fetch_add(&total_errors, 1);
    if (atomic_fetch_add(&printed_errors, 1) < 15) {     // chỉ in vài lỗi đầu
        char msg[512];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(msg, sizeof msg, fmt, ap);
        va_end(ap);
        fprintf(stderr, "  [client %d] %s: %s\n", id, op_name[op], msg);
    }
}

// ===================================================================
// Kết nối và đọc theo dòng
// ===================================================================

typedef struct {
    int fd;
    char buf[8192];
    int len;                        // số byte chưa xử lý trong buf
} Conn;

static int conn_open(Conn *c) {
    c->len = 0;
    c->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (c->fd < 0) return -1;
    int one = 1;                     // tắt Nagle để đo độ trễ chính xác
    setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
    inet_pton(AF_INET, host, &a.sin_addr);
    if (connect(c->fd, (struct sockaddr *)&a, sizeof a) < 0) {
        close(c->fd);
        c->fd = -1;
        return -1;
    }
    return 0;
}

static void conn_close(Conn *c) {
    if (c->fd >= 0) close(c->fd);
    c->fd = -1;
}

static int send_line(Conn *c, const char *line) {
    char tmp[256];
    int n = snprintf(tmp, sizeof tmp, "%s\n", line);
    for (int off = 0; off < n; ) {
        ssize_t w = send(c->fd, tmp + off, n - off, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        off += w;
    }
    return 0;
}

// Đọc một dòng (bỏ '\n'). Trả 1 nếu OK, 0 nếu server đóng kết nối, -1 nếu hết giờ / lỗi.
static int recv_line(Conn *c, char *out, int size, int wait_ms) {
    long deadline = now_us() + (long)wait_ms * 1000;
    for (;;) {
        char *nl = memchr(c->buf, '\n', c->len);
        if (nl) {
            int n = nl - c->buf;
            int copy = n < size - 1 ? n : size - 1;
            memcpy(out, c->buf, copy);
            out[copy] = '\0';
            if (copy && out[copy - 1] == '\r') out[copy - 1] = '\0';
            c->len -= n + 1;
            memmove(c->buf, nl + 1, c->len);
            return 1;
        }
        if (c->len == (int)sizeof c->buf) return -1;     // dòng dài bất thường
        long left = (deadline - now_us()) / 1000;
        if (left <= 0) return -1;
        struct pollfd p = { .fd = c->fd, .events = POLLIN };
        int r = poll(&p, 1, (int)left);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        ssize_t got = recv(c->fd, c->buf + c->len, sizeof c->buf - c->len, 0);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) return got == 0 ? 0 : -1;
        c->len += got;
    }
}

// Đọc dòng đầu tiên có mã bắt đầu bằng `code` (vd "105", "301").
// Các thông báo 3xx khác xen vào giữa (vd 302) được bỏ qua.
static int expect(Conn *c, const char *code, char *line, int size) {
    for (;;) {
        int r = recv_line(c, line, size, timeout_ms);
        if (r <= 0) {
            snprintf(line, size, r == 0 ? "server đóng kết nối" : "hết thời gian chờ");
            return 0;
        }
        if (strncmp(line, code, 3) == 0) return 1;
        if (line[0] == '3' && code[0] != '3') continue;   // thông báo bất đồng bộ
        if (line[0] == '3' && strncmp(line, "308", 3) != 0) continue;
        return 0;                                          // mã khác: lỗi
    }
}

// Gửi lệnh, chờ mã mong đợi, ghi lại độ trễ. Trả 1 nếu thành công.
static int request(Conn *c, LocalStats *ls, int op, int id,
                   const char *cmd, const char *code, char *line, int size) {
    long t0 = now_us();
    if (send_line(c, cmd) < 0) {
        fail(ls, op, id, "gửi '%s' thất bại", cmd);
        return 0;
    }
    if (!expect(c, code, line, size)) {
        fail(ls, op, id, "'%s' -> mong đợi %s, nhận '%s'", cmd, code, line);
        return 0;
    }
    add_sample(ls, op, now_us() - t0);
    return 1;
}

static void make_name(char *out, size_t size, int id) {
    snprintf(out, size, "%s%d", prefix, id);
}

// REGISTER (chấp nhận 200 nếu tài khoản đã có) rồi LOGIN
static int register_login(Conn *c, LocalStats *ls, int id) {
    char name[32], cmd[128], line[LINE_MAX_LEN];
    make_name(name, sizeof name, id);

    snprintf(cmd, sizeof cmd, "REGISTER %s pw", name);
    long t0 = now_us();
    send_line(c, cmd);
    int r = recv_line(c, line, sizeof line, timeout_ms);
    if (r == 1 && (!strncmp(line, "101", 3) || !strncmp(line, "200", 3))) {
        add_sample(ls, OP_REGISTER, now_us() - t0);
    } else {
        fail(ls, OP_REGISTER, id, "nhận '%s'", r == 1 ? line : "timeout/EOF");
        return 0;
    }

    snprintf(cmd, sizeof cmd, "LOGIN %s pw", name);
    return request(c, ls, OP_LOGIN, id, cmd, "102", line, sizeof line);
}

// ===================================================================
// Kịch bản
// ===================================================================

static pthread_barrier_t barrier;

typedef struct {
    int id;
    LocalStats ls;
    int connected;                  // capacity: 1 = được phục vụ, 2 = 309, 0 = lỗi
} Worker;

// ---- capacity: mở n kết nối cùng lúc, kiểm tra server nhận đúng MAX_CLIENTS ----
static void *run_capacity(void *arg) {
    Worker *w = arg;
    Conn c;
    char line[LINE_MAX_LEN];

    pthread_barrier_wait(&barrier);              // mọi thread connect cùng lúc
    long t0 = now_us();
    if (conn_open(&c) < 0) {
        fail(&w->ls, OP_CONNECT, w->id, "connect: %s", strerror(errno));
        pthread_barrier_wait(&barrier);
        return NULL;
    }
    add_sample(&w->ls, OP_CONNECT, now_us() - t0);

    // Bị từ chối thì server chủ động gửi 309 SERVER_FULL rồi đóng kết nối ngay.
    // Nếu không nhận gì sau 500 ms, gửi LIST: client được phục vụ (chưa đăng nhập) nhận 209.
    int r = recv_line(&c, line, sizeof line, 500);
    if (r == -1) {
        send_line(&c, "LIST");
        r = recv_line(&c, line, sizeof line, timeout_ms);
    }
    if (r == 1 && !strncmp(line, "209", 3)) w->connected = 1;
    else if (r == 1 && !strncmp(line, "309", 3)) w->connected = 2;
    else fail(&w->ls, OP_CONNECT, w->id, "phản hồi lạ: '%s'", r == 1 ? line : "timeout/EOF");

    pthread_barrier_wait(&barrier);              // giữ đủ n kết nối cùng một lúc
    usleep(hold_ms * 1000);
    if (w->connected == 1) request(&c, &w->ls, OP_QUIT, w->id, "QUIT", "111", line, sizeof line);
    conn_close(&c);
    return NULL;
}

// ---- list: đăng nhập rồi gửi LIST liên tục, đo độ trễ request/response ----
static void *run_list(void *arg) {
    Worker *w = arg;
    Conn c;
    char line[LINE_MAX_LEN];
    int ok = conn_open(&c) == 0;
    if (!ok) fail(&w->ls, OP_CONNECT, w->id, "connect: %s", strerror(errno));
    ok = ok && register_login(&c, &w->ls, w->id);

    pthread_barrier_wait(&barrier);              // tất cả bắt đầu bắn tải cùng lúc
    for (int k = 0; ok && k < iterations; k++) {
        long t0 = now_us();
        send_line(&c, "LIST");
        int n;
        if (!expect(&c, "104", line, sizeof line) || sscanf(line, "104 LIST_SUCCESS %d", &n) != 1) {
            fail(&w->ls, OP_LIST, w->id, "nhận '%s'", line);
            ok = 0;
            break;
        }
        for (int i = 0; i < n; i++) {             // đọc hết n dòng danh sách
            if (recv_line(&c, line, sizeof line, timeout_ms) != 1) {
                fail(&w->ls, OP_LIST, w->id, "thiếu dòng %d/%d", i + 1, n);
                ok = 0;
                break;
            }
        }
        if (ok) add_sample(&w->ls, OP_LIST, now_us() - t0);
    }
    if (ok) ok = request(&c, &w->ls, OP_LOGOUT, w->id, "LOGOUT", "103", line, sizeof line);
    if (ok) request(&c, &w->ls, OP_QUIT, w->id, "QUIT", "111", line, sizeof line);
    conn_close(&c);
    return NULL;
}

// ---- game: từng cặp client thách đấu nhau và đánh hết BOARD * BOARD ô (hoà) ----
//
// Bàn cờ hoà dựng theo mẫu board[r][c] = ((c/2 + r) % 2) ? 'O' : 'X'
// Với BOARD = 10: 50 ô X, 50 ô O, không có 5 quân liên tiếp ở bất kỳ hướng nào.
// Dùng ván hoà để điểm của mọi người luôn bằng 0 → không vướng luật chênh hạng ±10,
// và mỗi ván tạo tải lớn nhất có thể: 100 nước đi + log 308 có 103 dòng.
static int x_cells[113][2], o_cells[112][2];

static void build_draw_board(void) {
    int nx = 0, no = 0;
    for (int r = 0; r < BOARD; r++)
        for (int c = 0; c < BOARD; c++) {
            if ((c / 2 + r) % 2) { o_cells[no][0] = r; o_cells[no][1] = c; no++; }
            else                 { x_cells[nx][0] = r; x_cells[nx][1] = c; nx++; }
        }
}

// Đọc thông báo 308 và kiểm tra BOARD * BOARD nước, DRAW, đủ số dòng log.
static int read_match_end(Conn *c, LocalStats *ls, int id) {
    char line[LINE_MAX_LEN];
    if (!expect(c, "308", line, sizeof line)) {
        fail(ls, OP_MATCH, id, "mong đợi 308, nhận '%s'", line);
        return 0;
    }
    char start[32], end[32], winner[32], reason[32];
    int moves;
    if (sscanf(line, "308 MATCH_END %31s %31s %d %31s %31s", start, end, &moves, winner, reason) != 5 ||
        moves != BOARD * BOARD || strcmp(reason, "DRAW") != 0) {
        fail(ls, OP_MATCH, id, "308 sai: '%s'", line);
        return 0;
    }
    for (int i = 0; i < 2 + moves; i++) {
        if (recv_line(c, line, sizeof line, timeout_ms) != 1) {
            fail(ls, OP_MATCH, id, "log 308 thiếu dòng %d/%d", i + 1, 2 + moves);
            return 0;
        }
    }
    return 1;
}

static void *run_game(void *arg) {
    Worker *w = arg;
    Conn c;
    char line[LINE_MAX_LEN], cmd[64];
    int me = w->id, partner = me ^ 1;            // cặp (0,1), (2,3), ...
    int ok = conn_open(&c) == 0;
    if (!ok) fail(&w->ls, OP_CONNECT, me, "connect: %s", strerror(errno));
    ok = ok && register_login(&c, &w->ls, me);

    pthread_barrier_wait(&barrier);              // đợi mọi người đăng nhập xong

    for (int r = 0; ok && r < rounds; r++) {
        // Đổi người thách đấu mỗi ván; người thách đấu cầm X và đi trước.
        int challenger = (r % 2 == 0) ? (me & ~1) : (me | 1);
        int is_x = (me == challenger);
        long t_match = now_us();

        if (is_x) {
            char pname[32];
            make_name(pname, sizeof pname, partner);
            snprintf(cmd, sizeof cmd, "CHALLENGE %s", pname);
            ok = request(&c, &w->ls, OP_CHALLENGE, me, cmd, "105", line, sizeof line);
            if (ok && !expect(&c, "304", line, sizeof line)) {
                fail(&w->ls, OP_CHALLENGE, me, "mong đợi 304, nhận '%s'", line);
                ok = 0;
            }
        } else {
            int invite;
            char from[32];
            if (!expect(&c, "301", line, sizeof line) ||
                sscanf(line, "301 NEW_INVITE %d %31s", &invite, from) != 2) {
                fail(&w->ls, OP_ACCEPT, me, "mong đợi 301, nhận '%s'", line);
                ok = 0;
                break;
            }
            snprintf(cmd, sizeof cmd, "ACCEPT %d", invite);
            ok = request(&c, &w->ls, OP_ACCEPT, me, cmd, "106", line, sizeof line);
        }
        if (ok && !expect(&c, "305", line, sizeof line)) {
            fail(&w->ls, OP_MATCH, me, "mong đợi 305, nhận '%s'", line);
            ok = 0;
        }

        // X đánh nước 0, 2, 4, ...; O đánh nước 1, 3, 5, ... Tổng BOARD * BOARD nước.
        int mine = 0;
        for (int m = 0; ok && m < BOARD * BOARD; m++) {
            int my_turn = (m % 2 == 0) == is_x;
            if (my_turn) {
                int *cell = is_x ? x_cells[mine] : o_cells[mine];
                mine++;
                snprintf(cmd, sizeof cmd, "MOVE %d %d", cell[0], cell[1]);
                ok = request(&c, &w->ls, OP_MOVE, me, cmd, "109", line, sizeof line);
            } else if (!expect(&c, "307", line, sizeof line)) {
                fail(&w->ls, OP_MOVE, me, "mong đợi 307 (nước %d), nhận '%s'", m + 1, line);
                ok = 0;
            }
        }
        if (ok) ok = read_match_end(&c, &w->ls, me);
        if (ok && is_x) add_sample(&w->ls, OP_MATCH, now_us() - t_match);
    }
    if (ok) request(&c, &w->ls, OP_QUIT, me, "QUIT", "111", line, sizeof line);
    conn_close(&c);
    return NULL;
}

// ---- churn: kết nối, đăng nhập rồi ngắt đột ngột (không QUIT), lặp nhiều lần ----
// Kiểm tra server dọn dẹp đúng: không rò slot trong clients[], không giữ tài khoản online.
static void *run_churn(void *arg) {
    Worker *w = arg;
    char line[LINE_MAX_LEN];
    pthread_barrier_wait(&barrier);
    for (int k = 0; k < iterations; k++) {
        Conn c;
        long t0 = now_us();
        if (conn_open(&c) < 0) {
            fail(&w->ls, OP_CONNECT, w->id, "connect: %s", strerror(errno));
            continue;
        }
        add_sample(&w->ls, OP_CONNECT, now_us() - t0);
        // 207 ACCOUNT_IN_USE ở đây nghĩa là server chưa dọn phiên cũ
        if (k == 0) register_login(&c, &w->ls, w->id);
        else {
            char cmd[64], name[32];
            make_name(name, sizeof name, w->id);
            snprintf(cmd, sizeof cmd, "LOGIN %s pw", name);
            // Server có thể chưa kịp dọn kết nối trước (đóng là bất đồng bộ) → thử lại
            int done = 0;
            for (int attempt = 0; attempt < 50 && !done; attempt++) {
                long t1 = now_us();
                send_line(&c, cmd);
                int r = recv_line(&c, line, sizeof line, timeout_ms);
                if (r == 1 && !strncmp(line, "102", 3)) { add_sample(&w->ls, OP_LOGIN, now_us() - t1); done = 1; }
                else if (r == 1 && !strncmp(line, "207", 3)) usleep(10000);
                else break;
            }
            if (!done) fail(&w->ls, OP_LOGIN, w->id, "không đăng nhập lại được: '%s'", line);
        }
        if (k % 2) send_line(&c, "LIST");            // đóng khi server đang gửi dở
        conn_close(&c);                              // ngắt đột ngột
    }
    return NULL;
}

// Sau churn: server phải còn nhận đủ MAX_CLIENTS kết nối (không rò slot).
static int check_no_slot_leak(void) {
    Conn cs[SERVER_MAX_CLIENTS];
    char line[LINE_MAX_LEN];
    int served = 0;
    usleep(300000);                                  // chờ server đóng các kết nối cũ
    for (int i = 0; i < SERVER_MAX_CLIENTS; i++) {
        if (conn_open(&cs[i]) < 0) continue;
        send_line(&cs[i], "LIST");
        if (recv_line(&cs[i], line, sizeof line, timeout_ms) == 1 && !strncmp(line, "209", 3)) served++;
    }
    for (int i = 0; i < SERVER_MAX_CLIENTS; i++) conn_close(&cs[i]);
    printf("Kiểm tra rò slot: %d/%d kết nối mới được phục vụ\n", served, SERVER_MAX_CLIENTS);
    return served == SERVER_MAX_CLIENTS;
}

// ===================================================================
// Báo cáo
// ===================================================================

static int cmp_long(const void *a, const void *b) {
    long x = *(const long *)a, y = *(const long *)b;
    return (x > y) - (x < y);
}

static double pct(Samples *s, double p) {
    size_t i = (size_t)(p / 100.0 * (s->n - 1) + 0.5);
    return s->v[i] / 1000.0;
}

static void report(double seconds) {
    long total = 0;
    printf("\n%-11s %8s %6s %9s %9s %9s %9s %9s\n",
           "Lệnh", "Số lần", "Lỗi", "TB(ms)", "p50", "p95", "p99", "Max");
    printf("------------------------------------------------------------------------------\n");
    for (int op = 0; op < OP_COUNT; op++) {
        Samples *s = &stats[op];
        if (s->n == 0 && s->errors == 0) continue;
        if (op != OP_MATCH && op != OP_CONNECT) total += s->n;
        if (s->n == 0) {
            printf("%-11s %8zu %6ld %9s %9s %9s %9s %9s\n", op_name[op], s->n, s->errors, "-", "-", "-", "-", "-");
            continue;
        }
        qsort(s->v, s->n, sizeof(long), cmp_long);
        double sum = 0;
        for (size_t i = 0; i < s->n; i++) sum += s->v[i];
        printf("%-11s %8zu %6ld %9.2f %9.2f %9.2f %9.2f %9.2f\n", op_name[op], s->n, s->errors,
               sum / s->n / 1000.0, pct(s, 50), pct(s, 95), pct(s, 99), s->v[s->n - 1] / 1000.0);
    }
    printf("------------------------------------------------------------------------------\n");
    printf("Thời gian chạy: %.2f s | Tổng request thành công: %ld | Throughput: %.0f request/s\n",
           seconds, total, total / seconds);
}

static void usage(const char *prog) {
    printf("Cách dùng: %s [tuỳ chọn]\n"
           "  -s <kịch bản>  capacity | list | game | churn (mặc định list)\n"
           "  -n <số>        số client ảo chạy đồng thời (mặc định 100)\n"
           "  -k <số>        list: số lệnh LIST mỗi client; churn: số lần kết nối lại (mặc định 20)\n"
           "  -r <số>        game: số ván mỗi cặp (mặc định 1)\n"
           "  -H <host>      địa chỉ server (mặc định 127.0.0.1)\n"
           "  -p <port>      cổng server (mặc định 8080)\n"
           "  -t <ms>        thời gian chờ tối đa một phản hồi (mặc định 10000)\n"
           "  -w <ms>        capacity: thời gian giữ kết nối (mặc định 1000)\n", prog);
}

int main(int argc, char **argv) {
    int opt;
    while ((opt = getopt(argc, argv, "s:n:k:r:H:p:t:w:h")) != -1) {
        switch (opt) {
        case 's': scenario = optarg; break;
        case 'n': n_clients = atoi(optarg); break;
        case 'k': iterations = atoi(optarg); break;
        case 'r': rounds = atoi(optarg); break;
        case 'H': host = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 't': timeout_ms = atoi(optarg); break;
        case 'w': hold_ms = atoi(optarg); break;
        default: usage(argv[0]); return opt == 'h' ? 0 : 2;
        }
    }

    void *(*fn)(void *);
    if (!strcmp(scenario, "capacity")) fn = run_capacity;
    else if (!strcmp(scenario, "list")) fn = run_list;
    else if (!strcmp(scenario, "game")) fn = run_game;
    else if (!strcmp(scenario, "churn")) fn = run_churn;
    else { usage(argv[0]); return 2; }

    if (n_clients < 1) { fprintf(stderr, "-n phải >= 1\n"); return 2; }
    if (fn == run_game && n_clients % 2) n_clients--;      // cần số chẵn để ghép cặp
    if ((fn == run_list || fn == run_game || fn == run_churn) && n_clients > SERVER_MAX_CLIENTS) {
        fprintf(stderr, "Cảnh báo: -n %d > MAX_CLIENTS (%d): các client vượt quá sẽ nhận 309 và bị tính là lỗi.\n",
                n_clients, SERVER_MAX_CLIENTS);
    }

    // Tiền tố username theo thời gian để mỗi lần chạy dùng tài khoản mới.
    snprintf(prefix, sizeof prefix, "lt%ld", (long)(time(NULL) % 100000));
    build_draw_board();

    printf("Kịch bản: %s | Client đồng thời: %d | Server: %s:%d\n", scenario, n_clients, host, port);

    // Kiểm tra server có đang chạy không trước khi tạo tải
    Conn probe;
    if (conn_open(&probe) < 0) {
        fprintf(stderr, "Không kết nối được tới %s:%d (%s). Server đã chạy chưa?\n", host, port, strerror(errno));
        return 2;
    }
    conn_close(&probe);
    usleep(100000);

    Worker *workers = calloc(n_clients, sizeof(Worker));
    pthread_t *threads = calloc(n_clients, sizeof(pthread_t));
    pthread_barrier_init(&barrier, NULL, n_clients);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256 * 1024);

    long t0 = now_us();
    for (int i = 0; i < n_clients; i++) {
        workers[i].id = i;
        if (pthread_create(&threads[i], &attr, fn, &workers[i]) != 0) {
            fprintf(stderr, "Không tạo được thread %d\n", i);
            return 2;
        }
    }
    for (int i = 0; i < n_clients; i++) {
        pthread_join(threads[i], NULL);
        merge_stats(&workers[i].ls);
    }
    double seconds = (now_us() - t0) / 1e6;

    report(seconds);
    int pass = atomic_load(&total_errors) == 0;

    if (fn == run_capacity) {
        int served = 0, full = 0;
        for (int i = 0; i < n_clients; i++) {
            served += workers[i].connected == 1;
            full += workers[i].connected == 2;
        }
        int expect_served = n_clients < SERVER_MAX_CLIENTS ? n_clients : SERVER_MAX_CLIENTS;
        printf("Được phục vụ: %d (kỳ vọng %d) | Bị từ chối 309 SERVER_FULL: %d (kỳ vọng %d)\n",
               served, expect_served, full, n_clients - expect_served);
        pass = pass && served == expect_served && full == n_clients - expect_served;
    }
    if (fn == run_game) {
        printf("Số ván hoàn thành: %zu / %d\n", stats[OP_MATCH].n, n_clients / 2 * rounds);
    }
    if (fn == run_churn) {
        pass = check_no_slot_leak() && pass;
    }

    printf("KẾT QUẢ: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
