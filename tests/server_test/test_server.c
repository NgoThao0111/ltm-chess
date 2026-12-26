// Unit test cho server.c
// Biên dịch:
//   gcc -Wall -g -fsanitize=address,undefined tests/server_test/test_server.c -o tests/server_test/run_server_tests -pthread
// Đo coverage:
//   gcc -Wall -g -O0 --coverage tests/server_test/test_server.c -o tests/server_test/run_server_tests -pthread
//   ./tests/server_test/run_server_tests && gcov -o . tests/server_test/run_server_tests-test_server.gcda

// Chặn mọi lời gọi send() bên trong server.c để có thể chen một sự kiện
// (ví dụ: client khác ngắt kết nối) vào đúng thời điểm server sắp gửi.
// Lời gọi send() trong file test (sau #undef) vẫn là send() thật.
#include <sys/socket.h>
static ssize_t hooked_send(int fd, const void *buf, size_t len, int flags);
#define send(fd, buf, len, flags) hooked_send(fd, buf, len, flags)
#define main server_main      // đổi tên main của server
#include "../../server.c"
#undef main
#undef send
#include <poll.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/resource.h>

static int passed = 0, failed = 0;
#define CHECK(c) do { if (c) passed++; else { failed++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(act, exp) do { const char *a_ = (act), *e_ = (exp); \
    if (strcmp(a_, e_) == 0) passed++; else { failed++; \
    fprintf(stderr, "FAIL %s:%d\n  expected: %s  actual:   %s\n", \
            __FILE__, __LINE__, e_, a_); } } while (0)

static int peer[MAX_CLIENTS];          // đầu socket phía "client" của từng session

// Hook: ngay sau lần đầu server gửi tới hook_fd, nếu lúc đó server KHÔNG giữ
// lock (tức là thread khác có thể chen vào) thì chạy hook_fn.
static int hook_fd = -1;
static void (*hook_fn)(void);
static int hook_fired;
static ssize_t hooked_send(int fd, const void *buf, size_t len, int flags) {
    ssize_t r = send(fd, buf, len, flags);
    if (hook_fn != NULL && fd == hook_fd) {
        void (*fn)(void) = hook_fn;
        hook_fn = NULL;
        if (pthread_mutex_trylock(&lock) == 0) {    // EBUSY: đang giữ lock, không chen được
            pthread_mutex_unlock(&lock);
            hook_fired = 1;
            fn();
        }
    }
    return r;
}

// ===================================================================
// Hạ tầng test
// ===================================================================

static void set_timeout(int fd) {
    struct timeval tv = { .tv_sec = 1 };            // tránh test bị treo
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

// Cặp socket TCP thật trên loopback, để getpeername/inet_ntop hoạt động
static void tcp_pair(int *srv, int *cli) {
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET,
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof a;
    bind(l, (struct sockaddr *)&a, sizeof a);
    listen(l, 1);
    getsockname(l, (struct sockaddr *)&a, &len);
    *cli = socket(AF_INET, SOCK_STREAM, 0);
    connect(*cli, (struct sockaddr *)&a, sizeof a);
    *srv = accept(l, NULL, NULL);
    close(l);
    set_timeout(*cli);
}

static int new_session(void) {                       // client ở trạng thái CONNECTED
    for (int i = 0; i < MAX_CLIENTS; i++) if (!clients[i]) {
        int s, c; tcp_pair(&s, &c);
        clients[i] = calloc(1, sizeof(ClientSession));
        clients[i]->client_socket = s;
        clients[i]->array_index = i;
        clients[i]->state = CONNECTED;
        peer[i] = c;
        return i;
    }
    return -1;
}

static const char *recv_fd_line(int fd) {           // đọc 1 dòng; trả "" nếu hết thời gian chờ
    static char line[LOG_BUFFER]; int n = 0; char c;
    while (n < (int)sizeof line - 1 && recv(fd, &c, 1, 0) == 1) {
        line[n++] = c; if (c == '\n') break;
    }
    line[n] = '\0';
    return line;
}

static const char *recv_line(int i) { return recv_fd_line(peer[i]); }

static int no_more_message(int i) {                 // xác nhận server KHÔNG gửi gì thêm
    struct pollfd p = { .fd = peer[i], .events = POLLIN };
    return poll(&p, 1, 50) == 0;
}

static void drain(int i) {                          // bỏ qua mọi thông báo đang chờ
    while (!no_more_message(i) && recv_line(i)[0] != '\0') {}
}

static void reset_world(const char *users_txt) {
    for (int i = 0; i < MAX_CLIENTS; i++) if (clients[i]) {
        close(clients[i]->client_socket); close(peer[i]);
        free(clients[i]); clients[i] = NULL;
    }
    memset(invites, 0, sizeof invites);
    memset(matches, 0, sizeof matches);
    next_invite_id = next_match_id = 1;
    FILE *f = fopen(USER_FILE, "w"); fputs(users_txt, f); fclose(f);
    remove(MATCH_LOG_FILE);
}

static int cmd(int i, const char *c) { return handle_command(i, c); }

static int login(const char *u, const char *p) {    // trả về index ở trạng thái FREE
    int i = new_session(); char c[128];
    snprintf(c, sizeof c, "LOGIN %s %s", u, p);
    cmd(i, c); recv_line(i);                         // bỏ qua dòng 102
    return i;
}

static const char *read_file(const char *path) {
    static char buf[1 << 16];
    buf[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return buf;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

static int count_prefix_lines(const char *text, const char *prefix) {
    int n = 0; size_t len = strlen(prefix);
    for (const char *p = text; p && *p; ) {
        if (strncmp(p, prefix, len) == 0) n++;
        p = strchr(p, '\n');
        if (p) p++;
    }
    return n;
}

static int lowest_free_fd(void) {
    int fd = open("/dev/null", O_RDONLY);
    close(fd);
    return fd;
}

// Tạm tắt stderr khi gọi những nhánh lỗi có in log
static int saved_stderr = -1;
static void quiet_stderr(int on) {
    if (on) {
        fflush(stderr);
        saved_stderr = dup(2);
        int nul = open("/dev/null", O_WRONLY);
        dup2(nul, 2); close(nul);
    } else if (saved_stderr != -1) {
        fflush(stderr);
        dup2(saved_stderr, 2); close(saved_stderr);
        saved_stderr = -1;
    }
}

// "YYYY/MM/DD-hh:mm:ssAM" (giờ UTC+7) → time_t; trả -1 nếu sai định dạng.
static time_t parse_utc7(const char *s) {
    struct tm tm = {0};
    char ap[3] = "";
    int used = 0;
    if (sscanf(s, "%4d/%2d/%2d-%2d:%2d:%2d%2[APM]%n", &tm.tm_year, &tm.tm_mon, &tm.tm_mday,
               &tm.tm_hour, &tm.tm_min, &tm.tm_sec, ap, &used) != 7 || s[used] != '\0')
        return -1;
    if (tm.tm_hour < 1 || tm.tm_hour > 12 || (strcmp(ap, "AM") && strcmp(ap, "PM"))) return -1;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    tm.tm_hour = tm.tm_hour % 12 + (ap[0] == 'P' ? 12 : 0);
    return timegm(&tm) - 7 * 3600;
}

// Đọc trọn 1 thông báo 308 và kiểm tra từng dòng.
// Server in thời gian dạng "YYYY/MM/DD-hh:mm:ssAM" (không có dấu cách) nên header có 7 token.
static void check_match_end(int i, const char *winner, const char *reason,
                            const char *p0, int s0, const char *p1, int s1,
                            const Move *mv, int n) {
    char d1[64], d2[64], w[64], r[64], exp[128];
    int cnt = -1;
    const char *h = recv_line(i);
    CHECK(sscanf(h, "308 MATCH_END %63s %63s %d %63s %63s",
                 d1, d2, &cnt, w, r) == 5);
    // trận trong test vừa diễn ra → giờ bắt đầu/kết thúc phải sát giờ hiện tại theo UTC+7
    time_t now = time(NULL), t1 = parse_utc7(d1), t2 = parse_utc7(d2);
    CHECK(t1 != -1 && t1 <= now && now - t1 <= 60);
    CHECK(t2 != -1 && t2 <= now && now - t2 <= 60);
    CHECK(t1 <= t2);
    CHECK(cnt == n);
    CHECK_STR(w, winner);
    CHECK_STR(r, reason);
    snprintf(exp, sizeof exp, "%s 127.0.0.1 %d\n", p0, s0);
    CHECK_STR(recv_line(i), exp);
    snprintf(exp, sizeof exp, "%s 127.0.0.1 %d\n", p1, s1);
    CHECK_STR(recv_line(i), exp);
    int ok = 1;
    for (int k = 0; k < n; k++) {
        snprintf(exp, sizeof exp, "%d %s %d %d\n", k + 1, k % 2 ? p1 : p0,
                 mv[k].row, mv[k].column);
        if (strcmp(recv_line(i), exp) != 0) ok = 0;
    }
    CHECK(ok);
}

// Đưa một client vào trạng thái st. *other nhận index đối phương (nếu có).
static int make_in_state(SessionState st, int *other) {
    reset_world("u1 1 0\nu2 1 0\nu3 1 0\n");
    *other = -1;
    if (st == CONNECTED) return new_session();
    int a = login("u1", "1");
    if (st == FREE) return a;
    int b = login("u2", "1");
    *other = b;
    cmd(a, "CHALLENGE u2"); drain(a); drain(b);
    if (st == INVITING) return a;
    cmd(b, "ACCEPT 1"); drain(a); drain(b);
    return a;
}

// Tạo trận a (X) gặp b (O)
static void make_match(const char *users, int *a, int *b) {
    reset_world(users);
    *a = login("alice", "1");
    *b = login("bob", "1");
    cmd(*a, "CHALLENGE bob");
    cmd(*b, "ACCEPT 1");
    drain(*a); drain(*b);
}

// ===================================================================
// Nhóm A: hàm thuần
// ===================================================================

static void test_valid_username_password(void) {
    char s30[31], s31[32];
    memset(s30, 'a', 30); s30[30] = '\0';
    memset(s31, 'a', 31); s31[31] = '\0';
    CHECK(valid_username("") == 0);
    CHECK(valid_username(s30) == 1);
    CHECK(valid_username(s31) == 0);
    CHECK(valid_username("ab_c") == 0);
    CHECK(valid_username("ab1") == 1);
    CHECK(valid_password("") == 0);
    CHECK(valid_password("x") == 1);
    CHECK(valid_password(s30) == 1);
    CHECK(valid_password(s31) == 0);
}

static void test_is_command(void) {
    CHECK(is_command("LOGIN a", "LOGIN"));
    CHECK(!is_command("LOGINX", "LOGIN"));
    CHECK(!is_command("login", "LOGIN"));
    CHECK(!is_command(" LOGIN", "LOGIN"));
    CHECK(is_command("LIST", "LIST"));
    CHECK(is_command("LIST\t", "LIST"));
}

static void test_parse_move(void) {
    long r = 99, c = 99;
    CHECK(parse_move("MOVE 1 2", &r, &c) && r == 1 && c == 2);
    CHECK(parse_move("MOVE   3\t4  ", &r, &c) && r == 3 && c == 4);
    CHECK(!parse_move("MOVE 1", &r, &c));
    CHECK(!parse_move("MOVE a 2", &r, &c));
    CHECK(!parse_move("MOVE 1 2 3", &r, &c));
    CHECK(!parse_move("MOVE 1 2x", &r, &c));
    CHECK(!parse_move("MOVE1 2", &r, &c));
    CHECK(!parse_move("MOVE 1x2", &r, &c));
    CHECK(parse_move("MOVE -1 20", &r, &c) && r == -1 && c == 20);
}

static void test_has_five(void) {
    static Match m;
    // ngang, quân cuối ở giữa chuỗi
    memset(&m, 0, sizeof m);
    for (int c = 2; c <= 6; c++) m.board[3][c] = 'X';
    CHECK(has_five(&m, 3, 4) == 1);
    // chỉ 4 quân
    m.board[3][6] = '\0';
    CHECK(has_five(&m, 3, 4) == 0);
    // bị chặn bởi quân khác màu
    m.board[3][6] = 'O';
    CHECK(has_five(&m, 3, 4) == 0);
    // dọc
    memset(&m, 0, sizeof m);
    for (int r = 0; r < 5; r++) m.board[r][7] = 'O';
    CHECK(has_five(&m, 0, 7) == 1);
    // chéo '\'
    memset(&m, 0, sizeof m);
    for (int k = 0; k < 5; k++) m.board[5 + k][5 + k] = 'X';
    CHECK(has_five(&m, 9, 9) == 1);
    // chéo '/' sát mép phải trên
    memset(&m, 0, sizeof m);
    for (int k = 0; k < 5; k++) m.board[k][9 - k] = 'X';
    CHECK(has_five(&m, 0, 9) == 1);
    CHECK(has_five(&m, 2, 7) == 1);
    // 6 quân, sát mép dưới
    memset(&m, 0, sizeof m);
    for (int c = 4; c <= 9; c++) m.board[9][c] = 'O';
    CHECK(has_five(&m, 9, 9) == 1);
    // 4 quân chéo '/'
    memset(&m, 0, sizeof m);
    for (int k = 0; k < 4; k++) m.board[9 - k][k] = 'X';
    CHECK(has_five(&m, 9, 0) == 0);
}

static void test_get_rank(void) {
    reset_world("");
    CHECK(get_rank(0) == 1);                         // file rỗng
    remove(USER_FILE);
    CHECK(get_rank(5) == 1);                         // không có file
    reset_world("a 1 10\nb 1 10\nc 1 5\n");
    CHECK(get_rank(10) == 1);                        // bằng điểm → cùng hạng
    CHECK(get_rank(5) == 3);
    CHECK(get_rank(0) == 4);
    CHECK(get_rank(100) == 1);
}

static void test_find_add_account(void) {
    reset_world("alice pw 7\nbob x 3\n");
    Account acc;
    CHECK(find_account("bob", &acc) == 1);
    CHECK(strcmp(acc.username, "bob") == 0 && strcmp(acc.password, "x") == 0 && acc.score == 3);
    CHECK(find_account("alice", NULL) == 1);
    CHECK(find_account("carol", &acc) == 0);
    Account n = { "carol", "pp", 0 };
    CHECK(add_account(&n) == 0);
    CHECK(find_account("carol", &acc) == 1 && acc.score == 0);
    CHECK_STR(read_file(USER_FILE), "alice pw 7\nbob x 3\ncarol pp 0\n");
    remove(USER_FILE);
    CHECK(find_account("alice", &acc) == 0);         // không có file
    // add_account thất bại khi USER_FILE là thư mục
    mkdir(USER_FILE, 0700);
    CHECK(add_account(&n) == -1);
    rmdir(USER_FILE);
}

static void test_invites(void) {
    reset_world("");
    CHECK(find_invite(0) == NULL);
    CHECK(find_invite(-1) == NULL);
    Invite *x = add_invite(1, 2);
    Invite *y = add_invite(3, 4);
    CHECK(x && x->id == 1 && x->sender_index == 1 && x->receiver_index == 2);
    CHECK(y && y->id == 2);
    CHECK(find_invite(2) == y);
    CHECK(find_invite(3) == NULL);
    // đầy
    int added = 2;
    while (add_invite(5, 6)) added++;
    CHECK(added == MAX_INVITES);
    CHECK(add_invite(7, 8) == NULL);

    // cancel_invites_to
    reset_world("");
    int r = new_session(), s1 = new_session(), s2 = new_session(), o = new_session();
    clients[s1]->state = INVITING;
    clients[s2]->state = INVITING;
    Invite *i1 = add_invite(s1, r);
    Invite *i2 = add_invite(s2, r);
    Invite *i3 = add_invite(o, s1);                   // không liên quan tới r
    Invite *i4 = add_invite(60, r);                   // người gửi không còn kết nối
    int sockets[MAX_INVITES]; Invite cancelled[MAX_INVITES];
    int n = cancel_invites_to(r, sockets, cancelled);
    CHECK(n == 2);
    CHECK(sockets[0] == clients[s1]->client_socket && cancelled[0].id == 1);
    CHECK(sockets[1] == clients[s2]->client_socket && cancelled[1].id == 2);
    CHECK(clients[s1]->state == FREE && clients[s2]->state == FREE);
    CHECK(i1->id == 0 && i2->id == 0 && i4->id == 0 && i3->id == 3);
}

static void test_handle_wrong_state(void) {
    static const char *exp[4][4] = {
        /* mong đợi CONNECTED */ { NULL, "206 ALREADY_LOGGED_IN\n", "206 ALREADY_LOGGED_IN\n", "206 ALREADY_LOGGED_IN\n" },
        /* mong đợi FREE      */ { "209 NOT_AUTHENTICATED\n", NULL, "214 ALREADY_INVITING\n", "210 ALREADY_IN_GAME\n" },
        /* mong đợi INVITING  */ { "209 NOT_AUTHENTICATED\n", "218 NOT_INVITING\n", NULL, "210 ALREADY_IN_GAME\n" },
        /* mong đợi INGAME    */ { "209 NOT_AUTHENTICATED\n", "219 NOT_INGAME\n", "219 NOT_INGAME\n", NULL },
    };
    reset_world("");
    int i = new_session();
    for (int e = 0; e < 4; e++) {
        for (int c = 0; c < 4; c++) {
            handle_wrong_state(clients[i]->client_socket, e, c);
            if (exp[e][c]) CHECK_STR(recv_line(i), exp[e][c]);
            else CHECK(no_more_message(i));
        }
    }
    handle_wrong_state(clients[i]->client_socket, FREE, 42);   // trạng thái lạ: im lặng
    CHECK(no_more_message(i));
}

static void test_save_scores(void) {
    static Match m;
    reset_world("a p 1\nb p 2\nc p 3\n");
    int i = new_session(), j = new_session();
    strcpy(clients[i]->username, "a");
    strcpy(clients[j]->username, "c");
    memset(&m, 0, sizeof m);
    m.players[0] = i; m.players[1] = j;
    int scores[2] = { 10, 0 };
    CHECK(save_scores(&m, scores) == 0);
    CHECK_STR(read_file(USER_FILE), "a p 10\nb p 2\nc p 0\n");

    // thiếu user → -1, file gốc giữ nguyên
    strcpy(clients[j]->username, "zz");
    CHECK(save_scores(&m, scores) == -1);
    CHECK_STR(read_file(USER_FILE), "a p 10\nb p 2\nc p 0\n");
    CHECK(access(USER_FILE ".tmp", F_OK) != 0);

    // dòng hỏng
    strcpy(clients[j]->username, "c");
    FILE *f = fopen(USER_FILE, "w"); fputs("a p 1\nbroken\nc p 3\n", f); fclose(f);
    CHECK(save_scores(&m, scores) == -1);
    CHECK_STR(read_file(USER_FILE), "a p 1\nbroken\nc p 3\n");

    // không mở được file tạm
    f = fopen(USER_FILE, "w"); fputs("a p 1\nc p 3\n", f); fclose(f);
    mkdir(USER_FILE ".tmp", 0700);
    CHECK(save_scores(&m, scores) == -1);
    rmdir(USER_FILE ".tmp");

    // không có file
    remove(USER_FILE);
    CHECK(save_scores(&m, scores) == -1);
}

static void test_misc_helpers(void) {
    char buf[64];
    format_time(0, buf, sizeof buf);
    CHECK(strlen(buf) > 10);
    format_time(0, buf, 4);                           // buffer quá nhỏ → "-"
    CHECK_STR(buf, "-");

    reset_world("");
    CHECK(find_match(0) == NULL);
    CHECK(find_client_by_username("nobody") == -1);
    CHECK(is_online("nobody") == 0);

    static Match m;                                   // trận không active → bỏ qua
    memset(&m, 0, sizeof m);
    finish_match(&m, 0, "FIVE");
    CHECK(m.active == 0);
}

// ===================================================================
// Nhóm B: read_message
// ===================================================================

static void test_read_message(void) {
    int s, c; char msg[BUFFER];
    tcp_pair(&s, &c);

    send(c, "LIST\n", 5, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK_STR(msg, "LIST");

    send(c, "LI", 2, 0);
    usleep(10000);
    send(c, "ST\n", 3, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK_STR(msg, "LIST");

    send(c, "LIST\nLOGOUT\n", 12, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK_STR(msg, "LIST");
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK_STR(msg, "LOGOUT");

    static char big[2048];
    memset(big, 'A', 1023); big[1023] = '\n';
    send(c, big, 1024, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK(strlen(msg) == 1023);

    memset(big, 'A', 1024); big[1024] = '\n';
    memcpy(big + 1025, "LIST\n", 5);
    send(c, big, 1030, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_TOO_LONG);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);      // đồng bộ lại
    CHECK_STR(msg, "LIST");

    send(c, "LI\0ST\nLIST\n", 11, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_INVALID_MESSAGE);
    CHECK(read_message(s, msg, sizeof msg) == READ_OK);
    CHECK_STR(msg, "LIST");

    // \0 và quá dài cùng lúc → ưu tiên INVALID
    memset(big, 'A', 1100); big[3] = '\0'; big[1100] = '\n';
    send(c, big, 1101, 0);
    CHECK(read_message(s, msg, sizeof msg) == READ_INVALID_MESSAGE);

    CHECK(read_message(s, NULL, 10) == READ_ERROR);
    CHECK(read_message(s, msg, 0) == READ_ERROR);
    CHECK(read_message(-1, msg, sizeof msg) == READ_ERROR);

    close(c);
    CHECK(read_message(s, msg, sizeof msg) == READ_DISCONNECTED);
    close(s);

    // CRLF từ telnet
    reset_world("a 1 0\n");
    int i = new_session();
    send(peer[i], "LOGIN a 1\r\n", 11, 0);
    CHECK(read_message(clients[i]->client_socket, msg, sizeof msg) == READ_OK);
    cmd(i, msg);
    CHECK_STR(recv_line(i), "102 LOGIN_SUCCESS 0 1\n");
    CHECK(clients[i]->state == FREE);
    CHECK_STR(clients[i]->username, "a");
}

static void test_send_message_error(void) {
    reset_world("");
    int i = new_session();
    shutdown(clients[i]->client_socket, SHUT_WR);
    CHECK(send_message(clients[i]->client_socket, "hi\n") == SEND_ERROR);
    CHECK(send_message(clients[i]->client_socket, "") == SEND_OK);
}

// ===================================================================
// Nhóm C: thứ tự ưu tiên lỗi
// ===================================================================

static void test_error_priority(void) {
    reset_world("alice 1 0\nbob 1 0\n");
    int c = new_session();
    cmd(c, "FOO");           CHECK_STR(recv_line(c), "204 UNKNOWN_COMMAND\n");
    cmd(c, "login a b");     CHECK_STR(recv_line(c), "204 UNKNOWN_COMMAND\n");
    cmd(c, "LOGINX a b");    CHECK_STR(recv_line(c), "204 UNKNOWN_COMMAND\n");
    cmd(c, "");              CHECK_STR(recv_line(c), "204 UNKNOWN_COMMAND\n");
    cmd(c, "MOVE a b");      CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    cmd(c, "MOVE 1 2x");     CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    cmd(c, "CHALLENGE ghost"); CHECK_STR(recv_line(c), "209 NOT_AUTHENTICATED\n");
    cmd(c, "REGISTER x");    CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    cmd(c, "REGISTER x y z"); CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    CHECK(clients[c]->state == CONNECTED);

    int a = login("alice", "1");
    cmd(a, "LOGIN alice");   CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "ACCEPT 1abc");   CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "ACCEPT abc");    CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "ACCEPT 99999999999"); CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "ACCEPT 99999999999999999999999"); CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "DENY 1abc");     CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "LIST x");        CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "QUIT x");        CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "CHALLENGE");     CHECK_STR(recv_line(a), "203 SYNTAX_ERROR\n");
    cmd(a, "LOGIN alice sai"); CHECK_STR(recv_line(a), "206 ALREADY_LOGGED_IN\n");
    CHECK(clients[a]->state == FREE);
    CHECK(no_more_message(a) && no_more_message(c));
}

// Gọi thẳng các handler để phủ nhánh kiểm tra cú pháp dự phòng bên trong
static void test_handler_syntax_fallbacks(void) {
    reset_world("alice 1 0\n");
    int c = new_session();
    handle_register(c, "REGISTER x");   CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_login(c, "LOGIN x");         CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_challenge(c, "CHALLENGE");   CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_deny(c, "DENY x");           CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_accept(c, "ACCEPT 1 2");     CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_move(c, "MOVE 1");           CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    handle_surrender(c, "SURRENDER x"); CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    CHECK(handle_quit(c, "QUIT x") == 1);
    CHECK_STR(recv_line(c), "203 SYNTAX_ERROR\n");
    CHECK(handle_quit(c, "QUIT  ") == 0);
    CHECK_STR(recv_line(c), "111 QUIT_SUCCESS\n");
}

// ===================================================================
// Nhóm D: ma trận lệnh × trạng thái
// ===================================================================

static void test_state_matrix(void) {
    const char *A206 = "206 ALREADY_LOGGED_IN\n", *N209 = "209 NOT_AUTHENTICATED\n",
               *I214 = "214 ALREADY_INVITING\n", *G210 = "210 ALREADY_IN_GAME\n",
               *N218 = "218 NOT_INVITING\n", *N219 = "219 NOT_INGAME\n",
               *Q111 = "111 QUIT_SUCCESS\n";
    struct { const char *c; const char *exp[4]; } rows[] = {
        { "REGISTER x y", { NULL, A206, A206, A206 } },
        { "LOGIN x y",    { NULL, A206, A206, A206 } },
        { "LOGOUT",       { N209, NULL, I214, G210 } },
        { "LIST",         { N209, NULL, I214, G210 } },
        { "CHALLENGE x",  { N209, NULL, I214, G210 } },
        { "ACCEPT 1",     { N209, NULL, I214, G210 } },
        { "DENY 1",       { N209, NULL, I214, G210 } },
        { "CANCEL",       { N209, N218, NULL, G210 } },
        { "MOVE 0 0",     { N209, N219, N219, NULL } },
        { "SURRENDER",    { N209, N219, N219, NULL } },
        { "QUIT",         { Q111, Q111, Q111, Q111 } },
    };
    for (size_t r = 0; r < sizeof rows / sizeof rows[0]; r++) {
        for (int st = 0; st < 4; st++) {
            if (!rows[r].exp[st]) continue;
            int other;
            int a = make_in_state(st, &other);
            CHECK(clients[a]->state == (SessionState)st);
            int ret = cmd(a, rows[r].c);
            CHECK(ret == (strcmp(rows[r].c, "QUIT") == 0 ? 0 : 1));
            const char *got = recv_line(a);
            if (strcmp(got, rows[r].exp[st]) != 0)
                fprintf(stderr, "  [matrix] %s @ state %d\n", rows[r].c, st);
            CHECK_STR(got, rows[r].exp[st]);
            CHECK(clients[a]->state == (SessionState)st);   // không đổi trạng thái
            CHECK(no_more_message(a));
            if (other != -1) CHECK(no_more_message(other));
        }
    }
}

// ===================================================================
// Nhóm E: nghiệp vụ từng lệnh
// ===================================================================

static void test_login_success(void) {
    reset_world("alice 123 6\nbob 123 0\n");
    int a = new_session();
    cmd(a, "LOGIN alice 123");
    CHECK_STR(recv_line(a), "102 LOGIN_SUCCESS 6 1\n");
    CHECK(clients[a]->state == FREE);
    CHECK(clients[a]->score == 6);
    int b = new_session();
    cmd(b, "LOGIN bob 123");
    CHECK_STR(recv_line(b), "102 LOGIN_SUCCESS 0 2\n");
}

static void test_login_errors(void) {
    reset_world("alice 123 6\n");
    int a = new_session();
    cmd(a, "LOGIN alice sai");   CHECK_STR(recv_line(a), "205 WRONG_USERNAME_OR_PASSWORD\n");
    cmd(a, "LOGIN ghost 123");   CHECK_STR(recv_line(a), "205 WRONG_USERNAME_OR_PASSWORD\n");
    CHECK(clients[a]->state == CONNECTED);
    cmd(a, "LOGIN alice 123");   CHECK_STR(recv_line(a), "102 LOGIN_SUCCESS 6 1\n");
    int b = new_session();
    cmd(b, "LOGIN alice 123");   CHECK_STR(recv_line(b), "207 ACCOUNT_IN_USE\n");
    CHECK(clients[b]->state == CONNECTED);
    remove(USER_FILE);
    cmd(b, "LOGIN alice 123");   CHECK_STR(recv_line(b), "205 WRONG_USERNAME_OR_PASSWORD\n");
}

static void test_register(void) {
    char u31[40], p31[40], c[128];
    memset(u31, 'u', 31); u31[31] = '\0';
    memset(p31, 'p', 31); p31[31] = '\0';
    reset_world("alice 1 0\n");
    int s = new_session();
    cmd(s, "REGISTER bob pw");
    CHECK_STR(recv_line(s), "101 REGISTER_SUCCESS\n");
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob pw 0\n");
    CHECK(clients[s]->state == CONNECTED);
    cmd(s, "REGISTER alice x");  CHECK_STR(recv_line(s), "200 USERNAME_IN_USE\n");
    cmd(s, "REGISTER ab_c x");   CHECK_STR(recv_line(s), "201 INVALID_USERNAME\n");
    snprintf(c, sizeof c, "REGISTER %s x", u31);
    cmd(s, c);                   CHECK_STR(recv_line(s), "201 INVALID_USERNAME\n");
    snprintf(c, sizeof c, "REGISTER carol %s", p31);
    cmd(s, c);                   CHECK_STR(recv_line(s), "202 INVALID_PASSWORD\n");
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob pw 0\n");
    cmd(s, "LOGIN bob pw");      CHECK_STR(recv_line(s), "102 LOGIN_SUCCESS 0 1\n");

    // không ghi được file → 999
    int t = new_session();
    remove(USER_FILE);
    mkdir(USER_FILE, 0700);
    cmd(t, "REGISTER dave x");   CHECK_STR(recv_line(t), "999 UNKNOWN_ERROR\n");
    rmdir(USER_FILE);
}

static void test_logout(void) {
    reset_world("alice 1 0\nbob 1 0\ncarol 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1"), c = login("carol", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    cmd(b, "LOGOUT");
    CHECK_STR(recv_line(b), "103 LOGOUT_SUCCESS\n");
    CHECK_STR(recv_line(a), "302 INVITE_CANCELLED 1\n");
    CHECK(clients[a]->state == FREE && clients[b]->state == CONNECTED);
    CHECK(clients[b]->username[0] == '\0');
    CHECK(find_invite(1) == NULL);
    CHECK(no_more_message(a) && no_more_message(b) && no_more_message(c));
    cmd(b, "LOGIN bob 1");
    CHECK_STR(recv_line(b), "102 LOGIN_SUCCESS 0 1\n");
}

static void test_list(void) {
    reset_world("alice 1 0\n");
    int a = login("alice", "1");
    cmd(a, "LIST");
    CHECK_STR(recv_line(a), "104 LIST_SUCCESS 0\n");
    CHECK(no_more_message(a));

    // alice 100 (hạng 1), 11 người 50 điểm (hạng 2), bob 0 (hạng 13)
    reset_world("alice 1 100\ncarol 1 50\ndave 1 50\nerin 1 50\nfrank 1 50\ngina 1 50\n"
                "x1 1 50\nx2 1 50\nx3 1 50\nx4 1 50\nx5 1 50\nx6 1 50\nbob 1 0\n");
    a = login("alice", "1");
    int b = login("bob", "1"), c = login("carol", "1"), d = login("dave", "1"),
        e = login("erin", "1"), f = login("frank", "1"), g = login("gina", "1");
    cmd(d, "CHALLENGE erin"); cmd(e, "ACCEPT 1");       // dave, erin INGAME
    cmd(f, "CHALLENGE gina");                           // frank INVITING
    drain(d); drain(e); drain(f); drain(g);
    cmd(a, "LIST");
    CHECK_STR(recv_line(a), "104 LIST_SUCCESS 2\n");
    CHECK_STR(recv_line(a), "carol 2 50\n");
    CHECK_STR(recv_line(a), "gina 2 50\n");
    CHECK(no_more_message(a));
    cmd(b, "LIST");                                     // bob lệch > 10 với tất cả
    CHECK_STR(recv_line(b), "104 LIST_SUCCESS 0\n");
    CHECK(no_more_message(b));
    cmd(a, "CHALLENGE bob");
    CHECK_STR(recv_line(a), "213 RANK_INVALID\n");
    CHECK(clients[a]->state == FREE && no_more_message(b));
    cmd(c, "CHALLENGE erin");                           // trạng thái trước thứ hạng
    CHECK_STR(recv_line(c), "215 PLAYER_NOT_FREE\n");
}

static void test_challenge(void) {
    reset_world("alice 1 0\nbob 1 0\ncarol 1 0\ndave 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1"), c = login("carol", "1");
    cmd(a, "CHALLENGE alice"); CHECK_STR(recv_line(a), "208 SELF_CHALLENGE\n");
    cmd(a, "CHALLENGE dave");  CHECK_STR(recv_line(a), "211 PLAYER_OFFLINE\n");
    cmd(a, "CHALLENGE ghost"); CHECK_STR(recv_line(a), "212 UNKNOWN_USERNAME\n");
    CHECK(clients[a]->state == FREE);

    cmd(c, "CHALLENGE bob");
    CHECK_STR(recv_line(c), "105 CHALLENGE_SENT 1\n");
    CHECK_STR(recv_line(b), "301 NEW_INVITE 1 carol\n");
    CHECK(clients[c]->state == INVITING && clients[b]->state == FREE);

    cmd(a, "CHALLENGE carol"); CHECK_STR(recv_line(a), "215 PLAYER_NOT_FREE\n");

    // bob đang nhận lời mời từ carol mà lại gửi lời mời → carol nhận 302
    cmd(b, "CHALLENGE alice");
    CHECK_STR(recv_line(b), "105 CHALLENGE_SENT 2\n");
    CHECK_STR(recv_line(a), "301 NEW_INVITE 2 bob\n");
    CHECK_STR(recv_line(c), "302 INVITE_CANCELLED 1\n");
    CHECK(clients[c]->state == FREE && clients[b]->state == INVITING);
    CHECK(find_invite(1) == NULL && find_invite(2) != NULL);
    CHECK(no_more_message(a) && no_more_message(b) && no_more_message(c));

    // 217: invites[] đầy
    for (int i = 0; i < MAX_INVITES; i++)
        invites[i] = (Invite){ 1000 + i, 90, 91 };
    cmd(c, "CHALLENGE alice");
    CHECK_STR(recv_line(c), "217 SERVER_INVITE_FULL\n");
    CHECK(clients[c]->state == FREE && no_more_message(a));
}

static void test_challenge_then_deny(void) {
    reset_world("alice 1 0\nbob 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1");
    cmd(a, "CHALLENGE bob");
    CHECK_STR(recv_line(a), "105 CHALLENGE_SENT 1\n");
    CHECK_STR(recv_line(b), "301 NEW_INVITE 1 alice\n");
    CHECK(clients[a]->state == INVITING && clients[b]->state == FREE);
    cmd(b, "DENY 1");
    CHECK_STR(recv_line(b), "107 DENY_SUCCESS\n");
    CHECK_STR(recv_line(a), "303 INVITE_DENIED\n");
    CHECK(clients[a]->state == FREE);
    CHECK(no_more_message(a) && no_more_message(b));
}

static void test_deny_errors(void) {
    reset_world("alice 1 0\nbob 1 0\ncarol 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1"), c = login("carol", "1");
    cmd(b, "DENY 1");  CHECK_STR(recv_line(b), "216 UNKNOWN_INVITE\n");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    cmd(c, "DENY 1");  CHECK_STR(recv_line(c), "223 NOT_INVITE_RECEIVER\n");
    CHECK(clients[a]->state == INVITING && find_invite(1) != NULL);
    cmd(b, "DENY 1");  drain(b); drain(a);
    cmd(b, "DENY 1");  CHECK_STR(recv_line(b), "216 UNKNOWN_INVITE\n");
    // người gửi đã mất kết nối
    invites[0] = (Invite){ 77, 50, b };
    cmd(b, "DENY 77"); CHECK_STR(recv_line(b), "107 DENY_SUCCESS\n");
    CHECK(find_invite(77) == NULL);
    CHECK(no_more_message(a) && no_more_message(c));
}

static void test_accept(void) {
    reset_world("alice 1 0\nbob 1 0\ncarol 1 0\ndave 1 0\nerin 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1"), c = login("carol", "1"),
        d = login("dave", "1"), e = login("erin", "1");
    cmd(a, "CHALLENGE bob");   // 1
    cmd(c, "CHALLENGE bob");   // 2
    cmd(d, "CHALLENGE bob");   // 3
    drain(a); drain(b); drain(c); drain(d);
    cmd(b, "ACCEPT 1");
    CHECK_STR(recv_line(b), "106 ACCEPT_SUCCESS\n");
    CHECK_STR(recv_line(b), "305 NEW_MATCH 1 alice bob\n");
    CHECK_STR(recv_line(a), "304 INVITE_ACCEPTED\n");
    CHECK_STR(recv_line(a), "305 NEW_MATCH 1 alice bob\n");
    CHECK_STR(recv_line(c), "302 INVITE_CANCELLED 2\n");
    CHECK_STR(recv_line(d), "302 INVITE_CANCELLED 3\n");
    CHECK(clients[a]->state == INGAME && clients[b]->state == INGAME);
    CHECK(clients[c]->state == FREE && clients[d]->state == FREE);
    Match *m = find_match(a);
    CHECK(m && m == find_match(b) && m->players[0] == a && m->players[1] == b);
    CHECK(m && strcmp(m->ip_addresses[0], "127.0.0.1") == 0 && m->turn == 0);
    for (int i = 0; i < MAX_INVITES; i++) CHECK(invites[i].id == 0);
    CHECK(no_more_message(a) && no_more_message(b) && no_more_message(c) && no_more_message(d));

    cmd(c, "ACCEPT 2");  CHECK_STR(recv_line(c), "216 UNKNOWN_INVITE\n");
    cmd(c, "ACCEPT 99"); CHECK_STR(recv_line(c), "216 UNKNOWN_INVITE\n");
    cmd(c, "CHALLENGE dave"); drain(c); drain(d);        // id 4
    cmd(e, "ACCEPT 4");  CHECK_STR(recv_line(e), "223 NOT_INVITE_RECEIVER\n");
    CHECK(clients[e]->state == FREE && clients[c]->state == INVITING);
    // người gửi không còn INVITING → lời mời coi như hết hiệu lực
    clients[c]->state = FREE;
    cmd(d, "ACCEPT 4");  CHECK_STR(recv_line(d), "216 UNKNOWN_INVITE\n");
    CHECK(find_invite(4) == NULL && clients[d]->state == FREE);
    CHECK(no_more_message(c));
}

static void test_accept_server_errors(void) {
    // matches[] đầy → 999
    reset_world("alice 1 0\nbob 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    for (int i = 0; i < MAX_MATCHES; i++) {
        matches[i].active = 1; matches[i].players[0] = matches[i].players[1] = -1;
    }
    cmd(b, "ACCEPT 1");
    CHECK_STR(recv_line(b), "999 UNKNOWN_ERROR\n");
    CHECK(clients[a]->state == INVITING && clients[b]->state == FREE);
    CHECK(find_invite(1) != NULL && no_more_message(a));

    // getpeername thất bại (socket chưa kết nối) → 999
    memset(matches, 0, sizeof matches);
    close(clients[a]->client_socket);
    clients[a]->client_socket = socket(AF_INET, SOCK_STREAM, 0);
    cmd(b, "ACCEPT 1");
    CHECK_STR(recv_line(b), "999 UNKNOWN_ERROR\n");
    CHECK(find_match(a) == NULL && clients[b]->state == FREE);
}

static void test_cancel(void) {
    reset_world("alice 1 0\nbob 1 0\n");
    int a = login("alice", "1"), b = login("bob", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    cmd(a, "CANCEL");
    CHECK_STR(recv_line(a), "108 CANCEL_SUCCESS\n");
    CHECK_STR(recv_line(b), "302 INVITE_CANCELLED 1\n");
    CHECK(clients[a]->state == FREE && find_invite(1) == NULL);
    cmd(b, "ACCEPT 1");
    CHECK_STR(recv_line(b), "216 UNKNOWN_INVITE\n");
    // 222: INVITING nhưng không có lời mời
    clients[a]->state = INVITING;
    cmd(a, "CANCEL");
    CHECK_STR(recv_line(a), "222 CANNOT_CANCEL\n");
    CHECK(clients[a]->state == INVITING);
    CHECK(no_more_message(a) && no_more_message(b));
}

static void test_move_and_win(void) {
    int a, b;
    make_match("alice 1 0\nbob 1 0\ncarol 1 5\n", &a, &b);
    cmd(b, "MOVE 0 0");  CHECK_STR(recv_line(b), "220 NOT_IN_TURN\n");
    cmd(a, "MOVE 7 7");
    CHECK_STR(recv_line(a), "109 MOVE_SUCCESS\n");
    CHECK_STR(recv_line(b), "307 OPPONENT_MOVED 7 7\n");
    cmd(a, "MOVE 7 8");  CHECK_STR(recv_line(a), "220 NOT_IN_TURN\n");
    cmd(b, "MOVE 10 0"); CHECK_STR(recv_line(b), "221 INVALID_MOVE\n");
    cmd(b, "MOVE -1 3"); CHECK_STR(recv_line(b), "221 INVALID_MOVE\n");
    cmd(b, "MOVE 3 10"); CHECK_STR(recv_line(b), "221 INVALID_MOVE\n");
    cmd(b, "MOVE 3 -1"); CHECK_STR(recv_line(b), "221 INVALID_MOVE\n");
    cmd(b, "MOVE 7 7");  CHECK_STR(recv_line(b), "221 INVALID_MOVE\n");
    cmd(b, "MOVE 0 0");
    CHECK_STR(recv_line(b), "109 MOVE_SUCCESS\n");
    CHECK_STR(recv_line(a), "307 OPPONENT_MOVED 0 0\n");
    CHECK(no_more_message(a) && no_more_message(b));

    const Move mv[9] = { {7,7},{0,0},{7,8},{0,1},{7,9},{0,2},{7,6},{0,3},{7,5} };
    char c[32];
    for (int k = 2; k < 8; k++) {
        int p = k % 2 ? b : a;
        snprintf(c, sizeof c, "MOVE %d %d", mv[k].row, mv[k].column);
        cmd(p, c);
        CHECK_STR(recv_line(p), "109 MOVE_SUCCESS\n");
        drain(a); drain(b);
    }
    cmd(a, "MOVE 7 5");
    CHECK_STR(recv_line(a), "109 MOVE_SUCCESS\n");
    CHECK_STR(recv_line(b), "307 OPPONENT_MOVED 7 5\n");
    check_match_end(a, "alice", "FIVE", "alice", 3, "bob", 0, mv, 9);
    check_match_end(b, "alice", "FIVE", "alice", 3, "bob", 0, mv, 9);
    CHECK(no_more_message(a) && no_more_message(b));
    CHECK(clients[a]->state == FREE && clients[b]->state == FREE);
    CHECK(clients[a]->score == 3 && clients[b]->score == 0);
    CHECK(find_match(a) == NULL);
    CHECK_STR(read_file(USER_FILE), "alice 1 3\nbob 1 0\ncarol 1 5\n");
    const char *log = read_file(MATCH_LOG_FILE);
    CHECK(count_prefix_lines(log, "308 MATCH_END") == 1);
    CHECK(count_prefix_lines(log, "alice 127.0.0.1 3") == 1);
    CHECK(count_prefix_lines(log, "9 alice 7 5") == 1);
    // trận đã kết thúc
    cmd(b, "MOVE 1 1");  CHECK_STR(recv_line(b), "219 NOT_INGAME\n");
}

static void test_move_draw(void) {
    int a, b;
    make_match("alice 1 0\nbob 1 0\n", &a, &b);
    Match *m = find_match(a);
    CHECK(m != NULL);
    if (!m) return;
    for (int r = 0; r < BOARD_SIZE; r++)
        for (int c = 0; c < BOARD_SIZE; c++)
            m->board[r][c] = ((c / 2 + r) % 2) ? 'O' : 'X';
    int any_five = 0;
    for (int r = 0; r < BOARD_SIZE; r++)
        for (int c = 0; c < BOARD_SIZE; c++)
            any_five |= has_five(m, r, c);
    CHECK(any_five == 0);                              // mẫu bàn cờ không có chuỗi 5
    m->board[9][9] = '\0';
    for (int k = 0; k < MAX_MOVES - 1; k++)
        m->moves[k] = (Move){ k / BOARD_SIZE, k % BOARD_SIZE };
    m->move_count = MAX_MOVES - 1;
    m->turn = 1;
    cmd(b, "MOVE 9 9");
    CHECK_STR(recv_line(b), "109 MOVE_SUCCESS\n");
    CHECK_STR(recv_line(a), "307 OPPONENT_MOVED 9 9\n");
    check_match_end(a, "-", "DRAW", "alice", 0, "bob", 0, m->moves, MAX_MOVES);
    check_match_end(b, "-", "DRAW", "alice", 0, "bob", 0, m->moves, MAX_MOVES);
    CHECK(clients[a]->state == FREE && clients[b]->state == FREE);
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob 1 0\n");
}

static void test_surrender(void) {
    int a, b;
    make_match("alice 1 0\nbob 1 0\n", &a, &b);
    cmd(a, "MOVE 1 1"); drain(a); drain(b);
    cmd(b, "SURRENDER");
    CHECK_STR(recv_line(b), "110 SURRENDER_SUCCESS\n");
    const Move mv[1] = { {1,1} };
    check_match_end(b, "alice", "SURRENDER", "alice", 3, "bob", 0, mv, 1);
    check_match_end(a, "alice", "SURRENDER", "alice", 3, "bob", 0, mv, 1);
    CHECK(clients[a]->state == FREE && clients[b]->state == FREE);
    CHECK_STR(read_file(USER_FILE), "alice 1 3\nbob 1 0\n");

    // người cầm X đầu hàng
    cmd(a, "CHALLENGE bob"); cmd(b, "ACCEPT 2"); drain(a); drain(b);
    cmd(a, "SURRENDER");
    CHECK_STR(recv_line(a), "110 SURRENDER_SUCCESS\n");
    check_match_end(a, "bob", "SURRENDER", "alice", 0, "bob", 3, mv, 0);
    drain(b);
}

// Người thua bị trừ 3 điểm nhưng điểm không bao giờ xuống dưới 0
static void test_score_floor(void) {
    static const struct { int before, after; } t[] = { {0, 0}, {2, 0}, {3, 0}, {4, 1} };
    for (size_t k = 0; k < sizeof t / sizeof t[0]; k++) {
        int a, b;
        char users[64], exp[64];
        snprintf(users, sizeof users, "alice 1 1\nbob 1 %d\n", t[k].before);
        make_match(users, &a, &b);
        cmd(b, "SURRENDER");
        CHECK_STR(recv_line(b), "110 SURRENDER_SUCCESS\n");
        check_match_end(b, "alice", "SURRENDER", "alice", 4, "bob", t[k].after, NULL, 0);
        check_match_end(a, "alice", "SURRENDER", "alice", 4, "bob", t[k].after, NULL, 0);
        CHECK(clients[a]->score == 4 && clients[b]->score == t[k].after);
        snprintf(exp, sizeof exp, "alice 1 4\nbob 1 %d\n", t[k].after);
        CHECK_STR(read_file(USER_FILE), exp);
    }
}

static void test_ingame_without_match(void) {
    reset_world("alice 1 0\n");
    int a = login("alice", "1");
    clients[a]->state = INGAME;
    cmd(a, "MOVE 1 1");   CHECK_STR(recv_line(a), "999 UNKNOWN_ERROR\n");
    cmd(a, "SURRENDER");  CHECK_STR(recv_line(a), "999 UNKNOWN_ERROR\n");
}

static void test_finish_match_errors(void) {
    // không ghi được log trận
    int a, b;
    make_match("alice 1 0\nbob 1 0\n", &a, &b);
    mkdir(MATCH_LOG_FILE, 0700);
    quiet_stderr(1);
    cmd(a, "SURRENDER");
    quiet_stderr(0);
    rmdir(MATCH_LOG_FILE);
    CHECK_STR(recv_line(a), "110 SURRENDER_SUCCESS\n");
    CHECK_STR(recv_line(a), "999 UNKNOWN_ERROR\n");
    check_match_end(a, "bob", "SURRENDER", "alice", 0, "bob", 3, NULL, 0);
    CHECK_STR(recv_line(b), "999 UNKNOWN_ERROR\n");
    drain(b);
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob 1 3\n");   // điểm vẫn được lưu

    // không lưu được điểm (bob không còn trong file) → điểm giữ nguyên
    make_match("alice 1 0\nbob 1 0\n", &a, &b);
    FILE *f = fopen(USER_FILE, "w"); fputs("alice 1 0\n", f); fclose(f);
    quiet_stderr(1);
    cmd(b, "SURRENDER");
    quiet_stderr(0);
    CHECK_STR(recv_line(b), "110 SURRENDER_SUCCESS\n");
    CHECK_STR(recv_line(b), "999 UNKNOWN_ERROR\n");
    check_match_end(b, "alice", "SURRENDER", "alice", 0, "bob", 0, NULL, 0);
    CHECK(clients[a]->score == 0 && clients[b]->score == 0);
    CHECK(clients[a]->state == FREE && clients[b]->state == FREE);
    CHECK_STR(read_file(USER_FILE), "alice 1 0\n");
    CHECK(count_prefix_lines(read_file(MATCH_LOG_FILE), "308 MATCH_END") == 1);
}

static void test_disconnect_client(void) {
    // đang INGAME → đối thủ thắng DISCONNECT
    int a, b;
    make_match("alice 1 0\nbob 1 0\n", &a, &b);
    send(peer[a], "junk\nmore junk\n", 15, 0);       // dữ liệu chưa đọc bị bỏ qua
    usleep(10000);
    disconnect_client(a);
    CHECK(clients[a] == NULL);
    close(peer[a]);
    check_match_end(b, "bob", "DISCONNECT", "alice", 0, "bob", 3, NULL, 0);
    CHECK(clients[b]->state == FREE && no_more_message(b));
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob 1 3\n");
    CHECK(is_online("alice") == 0);

    // người gửi lời mời ngắt kết nối → người nhận nhận 302
    reset_world("alice 1 0\nbob 1 0\n");
    a = login("alice", "1"); b = login("bob", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    disconnect_client(a); close(peer[a]);
    CHECK_STR(recv_line(b), "302 INVITE_CANCELLED 1\n");
    CHECK(clients[b]->state == FREE && find_invite(1) == NULL);

    // người nhận lời mời ngắt kết nối → người gửi nhận 302 và về FREE
    reset_world("alice 1 0\nbob 1 0\n");
    a = login("alice", "1"); b = login("bob", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    disconnect_client(b); close(peer[b]);
    CHECK_STR(recv_line(a), "302 INVITE_CANCELLED 1\n");
    CHECK(clients[a]->state == FREE && find_invite(1) == NULL);

    // đối phương trong lời mời đã không còn
    reset_world("alice 1 0\n");
    a = login("alice", "1");
    invites[0] = (Invite){ 5, a, 60 };
    invites[1] = (Invite){ 6, 61, 62 };
    disconnect_client(a); close(peer[a]);
    CHECK(invites[0].id == 0 && invites[1].id == 6);
}

// ===================================================================
// Nhóm G: handle_client trong thread
// ===================================================================

static void test_handle_client(void) {
    reset_world("alice 1 0\nbob 1 0\n");
    int b = login("bob", "1");
    int s = new_session();
    int p = peer[s];
    pthread_t t;
    pthread_create(&t, NULL, handle_client, clients[s]);

    static char big[1200];
    memset(big, 'F', 1100); big[1100] = '\n';
    send(p, "LIST\n", 5, 0);
    CHECK_STR(recv_fd_line(p), "209 NOT_AUTHENTICATED\n");
    send(p, big, 1101, 0);
    CHECK_STR(recv_fd_line(p), "227 MESSAGE_TOO_LONG\n");
    send(p, "LI\0ST\n", 6, 0);
    CHECK_STR(recv_fd_line(p), "203 SYNTAX_ERROR\n");
    send(p, "LOGIN alice 1\r\n", 15, 0);
    CHECK_STR(recv_fd_line(p), "102 LOGIN_SUCCESS 0 1\n");
    send(p, "CHALLENGE bob\n", 14, 0);
    CHECK_STR(recv_fd_line(p), "105 CHALLENGE_SENT 1\n");
    CHECK_STR(recv_line(b), "301 NEW_INVITE 1 alice\n");
    send(p, "QUIT\n", 5, 0);
    CHECK_STR(recv_fd_line(p), "111 QUIT_SUCCESS\n");
    pthread_join(t, NULL);
    CHECK(clients[s] == NULL);
    CHECK_STR(recv_line(b), "302 INVITE_CANCELLED 1\n");
    CHECK(recv(p, big, 1, 0) == 0);                   // server đã đóng kết nối
    close(p);
    CHECK(is_online("alice") == 0);

    // client tự đóng kết nối
    s = new_session(); p = peer[s];
    pthread_create(&t, NULL, handle_client, clients[s]);
    send(p, "LOGIN alice 1\n", 14, 0);
    CHECK_STR(recv_fd_line(p), "102 LOGIN_SUCCESS 0 1\n");
    close(p);
    pthread_join(t, NULL);
    CHECK(clients[s] == NULL && is_online("alice") == 0);

    // không gửi được 227 / 203 → thoát vòng lặp
    for (int k = 0; k < 2; k++) {
        s = new_session(); p = peer[s];
        shutdown(clients[s]->client_socket, SHUT_WR);
        if (k == 0) send(p, big, 1101, 0);
        else send(p, "A\0B\n", 4, 0);
        pthread_create(&t, NULL, handle_client, clients[s]);
        pthread_join(t, NULL);
        CHECK(clients[s] == NULL);
        close(p);
    }
}

// ===================================================================
// Nhóm H: dọn dẹp khi QUIT qua đúng đường handle_client → disconnect_client
// ===================================================================

// Chạy handle_client cho session i, gửi QUIT, đợi thread kết thúc.
static void quit_via_handle_client(int i) {
    pthread_t t;
    pthread_create(&t, NULL, handle_client, clients[i]);
    send(peer[i], "QUIT\n", 5, 0);
    pthread_join(t, NULL);
    CHECK(clients[i] == NULL);
    CHECK_STR(recv_line(i), "111 QUIT_SUCCESS\n");
}

static void closed_by_server(int i) {               // đọc hết phần còn lại rồi phải gặp EOF
    drain(i);
    char ch;
    CHECK(recv(peer[i], &ch, 1, 0) == 0);
    close(peer[i]);
}

static void test_quit_cleanup(void) {
    // QUIT khi INGAME: đối thủ thắng, điểm/log được lưu, slot trận được giải phóng
    int a, b;
    make_match("alice 1 0\nbob 1 0\ncarol 1 0\n", &a, &b);
    cmd(a, "MOVE 7 7"); drain(a); drain(b);
    quit_via_handle_client(a);
    closed_by_server(a);
    const Move mv[1] = { {7, 7} };
    check_match_end(b, "bob", "DISCONNECT", "alice", 0, "bob", 3, mv, 1);
    CHECK(no_more_message(b));
    CHECK(clients[b]->state == FREE && find_match(b) == NULL);
    for (int i = 0; i < MAX_MATCHES; i++) CHECK(matches[i].active == 0);
    CHECK_STR(read_file(USER_FILE), "alice 1 0\nbob 1 3\ncarol 1 0\n");
    CHECK(count_prefix_lines(read_file(MATCH_LOG_FILE), "308 MATCH_END") == 1);
    // client mới nhận lại đúng index cũ không được thừa hưởng trận / lời mời cũ
    int n = login("carol", "1");
    CHECK(n == a);
    CHECK(clients[n]->state == FREE && find_match(n) == NULL);
    cmd(b, "MOVE 0 0");  CHECK_STR(recv_line(b), "219 NOT_INGAME\n");
    cmd(n, "MOVE 0 0");  CHECK_STR(recv_line(n), "219 NOT_INGAME\n");

    // QUIT khi FREE và đang nhận nhiều lời mời: mọi người gửi nhận 302 và về FREE
    reset_world("alice 1 0\nbob 1 0\ncarol 1 0\n");
    a = login("alice", "1"); b = login("bob", "1"); int c = login("carol", "1");
    cmd(b, "CHALLENGE alice"); cmd(c, "CHALLENGE alice");
    drain(a); drain(b); drain(c);
    quit_via_handle_client(a);
    closed_by_server(a);
    CHECK_STR(recv_line(b), "302 INVITE_CANCELLED 1\n");
    CHECK_STR(recv_line(c), "302 INVITE_CANCELLED 2\n");
    CHECK(clients[b]->state == FREE && clients[c]->state == FREE);
    for (int i = 0; i < MAX_INVITES; i++) CHECK(invites[i].id == 0);
    CHECK(no_more_message(b) && no_more_message(c));

    // QUIT khi INVITING: lời mời bị huỷ, kể cả khi người gửi đăng nhập lại
    reset_world("alice 1 0\nbob 1 0\n");
    a = login("alice", "1"); b = login("bob", "1");
    cmd(a, "CHALLENGE bob"); drain(a); drain(b);
    quit_via_handle_client(a);
    closed_by_server(a);
    CHECK_STR(recv_line(b), "302 INVITE_CANCELLED 1\n");
    n = login("alice", "1");
    CHECK(clients[n]->state == FREE);
    cmd(b, "ACCEPT 1");  CHECK_STR(recv_line(b), "216 UNKNOWN_INVITE\n");
    CHECK(clients[b]->state == FREE && find_match(b) == NULL);
    CHECK(no_more_message(n) && no_more_message(b));
}

// ===================================================================
// Nhóm I: socket của client đã ngắt kết nối bị tái sử dụng
// ===================================================================
// Một handler lấy client_socket của NGƯỜI KHÁC khi giữ lock, mở lock, rồi mới
// send_message. Trong khoảng hở đó thread của người kia có thể disconnect
// (close fd) và accept() trong main nhận ngay số fd vừa được giải phóng cho
// client mới. Thông báo sẽ bị gửi nhầm sang client mới (và nếu send lỗi thì
// send_message còn shutdown() nhầm socket của client mới).
// Test dùng hooked_send để chen đúng chuỗi sự kiện đó vào trước lần gửi
// đầu tiên của handler (lúc lock đã được mở).

static int victim, newcomer;

static void victim_leaves_and_fd_is_reused(void) {
    int fd = clients[victim]->client_socket;
    disconnect_client(victim);                       // thread của victim kết thúc
    close(peer[victim]);
    int i = new_session();                           // accept() trả về fd thấp nhất còn trống
    if (clients[i]->client_socket != fd) {
        dup2(clients[i]->client_socket, fd);
        close(clients[i]->client_socket);
        clients[i]->client_socket = fd;
    }
    newcomer = i;
}

static void test_stale_socket_after_disconnect(void) {
    struct {
        const char *name;
        const char *setup_a;   // lệnh của alice trước khi test
        int actor_is_a;        // ai gửi lệnh: 1 = alice, 0 = bob
        const char *command;
        const char *reply;     // phản hồi cho người gửi lệnh
    } cases[] = {
        // alice huỷ lời mời; bob (người nhận) rời đi đúng lúc
        { "CANCEL",    "CHALLENGE bob", 1, "CANCEL",        "108 CANCEL_SUCCESS\n" },
        // bob từ chối; alice (người gửi) rời đi đúng lúc
        { "DENY",      "CHALLENGE bob", 0, "DENY 1",        "107 DENY_SUCCESS\n" },
        // bob đăng xuất khi đang nhận lời mời; alice rời đi đúng lúc
        { "LOGOUT",    "CHALLENGE bob", 0, "LOGOUT",        "103 LOGOUT_SUCCESS\n" },
        // alice thách đấu bob; bob rời đi đúng lúc
        { "CHALLENGE", NULL,            1, "CHALLENGE bob", "105 CHALLENGE_SENT 1\n" },
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        reset_world("alice 1 0\nbob 1 0\n");
        int a = login("alice", "1"), b = login("bob", "1");
        if (cases[k].setup_a) { cmd(a, cases[k].setup_a); drain(a); drain(b); }
        int actor = cases[k].actor_is_a ? a : b;
        victim = cases[k].actor_is_a ? b : a;
        newcomer = -1;
        hook_fired = 0;
        hook_fd = clients[actor]->client_socket;     // chen vào lúc server gửi phản hồi cho actor
        hook_fn = victim_leaves_and_fd_is_reused;
        cmd(actor, cases[k].command);
        hook_fn = NULL; hook_fd = -1;
        CHECK_STR(recv_line(actor), cases[k].reply);
        if (!hook_fired) continue;                   // server gửi khi còn giữ lock → không có khoảng hở
        int leaked = !no_more_message(newcomer);
        if (leaked) {
            const char *l = recv_line(newcomer);
            fprintf(stderr, "  [stale fd] %s: client mới nhận nhầm \"%.*s\"\n",
                    cases[k].name, (int)strcspn(l, "\n"), l);
        }
        CHECK(!leaked);                              // client mới không được nhận gì
    }
}

// ===================================================================
// Kiểm thử toàn hệ thống qua server_main
// ===================================================================

static int server_ret;
static void *server_thread(void *arg) { (void)arg; server_ret = server_main(); return NULL; }

static int connect_server(void) {
    int c = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    if (connect(c, (struct sockaddr *)&a, sizeof a) != 0) { close(c); return -1; }
    set_timeout(c);
    return c;
}

static int all_clients_gone(void) {
    for (int k = 0; k < 200; k++) {
        int any = 0;
        pthread_mutex_lock(&lock);
        for (int i = 0; i < MAX_CLIENTS; i++) if (clients[i]) any = 1;
        pthread_mutex_unlock(&lock);
        if (!any) return 1;
        usleep(10000);
    }
    return 0;
}

static void test_server_main(void) {
    reset_world("");

    // cổng đang bị chiếm → bind lỗi
    int blocker = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(blocker, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT) };
    if (bind(blocker, (struct sockaddr *)&a, sizeof a) != 0) {
        fprintf(stderr, "SKIP test_server_main: cổng %d đang được dùng\n", PORT);
        close(blocker);
        return;
    }
    listen(blocker, 1);
    quiet_stderr(1);
    int r1 = server_main();
    quiet_stderr(0);
    CHECK(r1 == 1);
    close(blocker);

    // hết file descriptor → socket() lỗi
    struct rlimit old, lim;
    getrlimit(RLIMIT_NOFILE, &old);
    lim = old;
    lim.rlim_cur = (rlim_t)lowest_free_fd();
    quiet_stderr(1);                                  // quiet trước để dup không bị chặn
    setrlimit(RLIMIT_NOFILE, &lim);
    int r2 = server_main();
    setrlimit(RLIMIT_NOFILE, &old);
    quiet_stderr(0);
    CHECK(r2 == 1);

    // chạy server thật trong thread
    int lfd = lowest_free_fd();                       // socket() của server sẽ nhận fd này
    pthread_t t;
    pthread_create(&t, NULL, server_thread, NULL);
    int listening = 0;
    for (int k = 0; k < 500 && !listening; k++) {
        int v = 0; socklen_t l = sizeof v;
        if (getsockopt(lfd, SOL_SOCKET, SO_ACCEPTCONN, &v, &l) == 0 && v) listening = 1;
        else usleep(2000);
    }
    CHECK(listening);
    if (!listening) return;

    int c1 = connect_server();
    CHECK(c1 >= 0);
    send(c1, "LIST\n", 5, 0);
    CHECK_STR(recv_fd_line(c1), "209 NOT_AUTHENTICATED\n");
    send(c1, "REGISTER e2e pw\n", 16, 0);
    CHECK_STR(recv_fd_line(c1), "101 REGISTER_SUCCESS\n");
    send(c1, "LOGIN e2e pw\n", 13, 0);
    CHECK_STR(recv_fd_line(c1), "102 LOGIN_SUCCESS 0 1\n");
    send(c1, "QUIT\n", 5, 0);
    CHECK_STR(recv_fd_line(c1), "111 QUIT_SUCCESS\n");
    char ch;
    CHECK(recv(c1, &ch, 1, 0) == 0);
    close(c1);
    CHECK(all_clients_gone());

    // clients[] đầy → 309
    static ClientSession dummy[MAX_CLIENTS];
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        memset(&dummy[i], 0, sizeof dummy[i]);
        dummy[i].client_socket = -1;
        clients[i] = &dummy[i];
    }
    pthread_mutex_unlock(&lock);
    int c2 = connect_server();
    CHECK(c2 >= 0);
    CHECK_STR(recv_fd_line(c2), "309 SERVER_FULL\n");
    close(c2);
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_CLIENTS; i++) clients[i] = NULL;
    pthread_mutex_unlock(&lock);

    // dừng server: accept() lỗi → thoát vòng lặp
    quiet_stderr(1);
    shutdown(lfd, SHUT_RDWR);
    pthread_join(t, NULL);
    quiet_stderr(0);
    CHECK(server_ret == 1);
}

// ===================================================================

int main(void) {
    char dir[] = "/tmp/caro_test_XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) != 0) { perror("tmpdir"); return 2; }

    // log của server (printf) không làm rối kết quả test
    fflush(stdout);
    int saved_stdout = dup(1);
    int nul = open("/dev/null", O_WRONLY);
    dup2(nul, 1); close(nul);

    // Nhóm A
    test_valid_username_password();
    test_is_command();
    test_parse_move();
    test_has_five();
    test_get_rank();
    test_find_add_account();
    test_invites();
    test_handle_wrong_state();
    test_save_scores();
    test_misc_helpers();
    // Nhóm B
    test_read_message();
    test_send_message_error();
    // Nhóm C
    test_error_priority();
    test_handler_syntax_fallbacks();
    // Nhóm D
    test_state_matrix();
    // Nhóm E + F
    test_login_success();
    test_login_errors();
    test_register();
    test_logout();
    test_list();
    test_challenge();
    test_challenge_then_deny();
    test_deny_errors();
    test_accept();
    test_accept_server_errors();
    test_cancel();
    test_move_and_win();
    test_move_draw();
    test_surrender();
    test_score_floor();
    test_ingame_without_match();
    test_finish_match_errors();
    test_disconnect_client();
    // Nhóm G
    test_handle_client();
    // Nhóm H + I
    test_quit_cleanup();
    test_stale_socket_after_disconnect();
    test_server_main();

    reset_world("");
    remove(USER_FILE);
    remove(MATCH_LOG_FILE);
    if (chdir("/tmp") == 0) rmdir(dir);

    fflush(stdout);
    dup2(saved_stdout, 1); close(saved_stdout);
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
