// Unit test cho client.c
// Biên dịch:
//   gcc -Wall -g -fsanitize=address,undefined tests/client_test/test_client.c -o tests/client_test/run_client_tests -pthread
// Đo coverage:
//   gcc -Wall -g -O0 --coverage tests/client_test/test_client.c -o tests/client_test/run_client_tests -pthread
//   ./tests/client_test/run_client_tests && gcov -b -o tests/client_test tests/client_test/run_client_tests-test_client.gcda

// Nạp trước mọi header mà client.c dùng, để các macro hook bên dưới chỉ tác động
// lên mã của client.c chứ không đụng tới khai báo trong header hệ thống.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

// ===================================================================
// Hook các lời gọi hệ thống của client.c
// ===================================================================

// Khi times > 0, lời gọi tương ứng trả về ngay `ret` với errno = `err` mà không gọi hàm thật.
typedef struct { int times, ret, err; } Fault;
static Fault f_socket, f_select, f_recv, f_read, f_send;

static int fault_hit(Fault *f) {
    if (f->times <= 0) return 0;
    f->times--;
    errno = f->err;
    return 1;
}

static size_t send_limit;               // > 0: mỗi lần send() chỉ gửi tối đa ngần này byte
static int send_calls;
static int fake_port;                   // cổng thật của server giả
static struct sockaddr_in asked_addr;   // địa chỉ mà client yêu cầu kết nối tới
static int tcflush_calls, tcflush_wrong_args;

static int hooked_socket(int domain, int type, int proto) {
    if (fault_hit(&f_socket)) return f_socket.ret;
    return socket(domain, type, proto);
}
// Ghi lại địa chỉ client yêu cầu rồi chuyển hướng sang server giả, nên không cần cổng 8080
static int hooked_connect(int fd, const struct sockaddr *addr, socklen_t len) {
    memcpy(&asked_addr, addr, sizeof asked_addr);
    struct sockaddr_in to = asked_addr;
    to.sin_port = htons(fake_port);
    return connect(fd, (struct sockaddr *)&to, len);
}
static int hooked_select(int n, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv) {
    if (fault_hit(&f_select)) return f_select.ret;
    return select(n, r, w, e, tv);
}
static ssize_t hooked_recv(int fd, void *buf, size_t len, int flags) {
    if (fault_hit(&f_recv)) return f_recv.ret;
    return recv(fd, buf, len, flags);
}
static ssize_t hooked_read(int fd, void *buf, size_t len) {
    if (fault_hit(&f_read)) return f_read.ret;
    return read(fd, buf, len);
}
static ssize_t hooked_send(int fd, const void *buf, size_t len, int flags) {
    send_calls++;
    if (fault_hit(&f_send)) return f_send.ret;
    if (send_limit > 0 && len > send_limit) len = send_limit;
    return send(fd, buf, len, flags);
}
static int hooked_tcflush(int fd, int queue) {
    tcflush_calls++;
    if (fd != STDIN_FILENO || queue != TCIFLUSH) tcflush_wrong_args++;
    return 0;
}

#define socket(domain, type, proto)  hooked_socket(domain, type, proto)
#define connect(fd, addr, len)       hooked_connect(fd, addr, len)
#define select(n, r, w, e, tv)       hooked_select(n, r, w, e, tv)
#define recv(fd, buf, len, flags)    hooked_recv(fd, buf, len, flags)
#define read(fd, buf, len)           hooked_read(fd, buf, len)
#define send(fd, buf, len, flags)    hooked_send(fd, buf, len, flags)
#define tcflush(fd, queue)           hooked_tcflush(fd, queue)
#define main client_main             // đổi tên main của client
#include "../../client.c"
#undef main
#undef tcflush
#undef send
#undef read
#undef recv
#undef select
#undef connect
#undef socket

// ===================================================================
// Hạ tầng test
// ===================================================================

static int passed = 0, failed = 0;
#define CHECK(c) do { if (c) passed++; else { failed++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_STR(act, exp) do { const char *a_ = (act), *e_ = (exp); \
    if (strcmp(a_, e_) == 0) passed++; else { failed++; \
    fprintf(stderr, "FAIL %s:%d\n--- expected:\n%s\n--- actual:\n%s\n", \
            __FILE__, __LINE__, e_, a_); } } while (0)

static int cap_fd;                      // file tạm hứng toàn bộ stdout của client

// Đọc những gì đã THỰC SỰ được ghi ra stdout (không tự fflush hộ client)
static const char *cap_read(void) {
    static char buf[1 << 16];
    ssize_t n = pread(cap_fd, buf, sizeof buf - 1, 0);
    buf[n > 0 ? n : 0] = '\0';
    return buf;
}
static void cap_reset(void) {
    fflush(stdout);
    if (ftruncate(cap_fd, 0) != 0) perror("ftruncate");
}
static const char *cap_text(void) { fflush(stdout); return cap_read(); }

// Đưa toàn bộ biến toàn cục của client.c và các hook về trạng thái ban đầu
static void reset_client(void) {
    reset_board();
    my_symbol = 'X';
    my_turn = last_row = last_col = 0;
    line_length = moves_left = players_left = list_left = 0;
    my_username[0] = pending_username[0] = '\0';
    Fault none = {0};
    f_socket = f_select = f_recv = f_read = f_send = none;
    send_limit = 0;
    send_calls = tcflush_calls = tcflush_wrong_args = 0;
    memset(&asked_addr, 0, sizeof asked_addr);
    cap_reset();
}

// Xử lý 1 dòng (không có '\n') và trả về phần client in ra
static const char *out_line(const char *l) {
    cap_reset();
    handle_server_line(l);
    return cap_text();
}
// Đưa dữ liệu thô như vừa recv() được và trả về phần client in ra
static const char *out_data(const char *data) {
    cap_reset();
    handle_server_data(data, (int)strlen(data));
    return cap_text();
}

static int count_cells(char symbol) {
    int n = 0;
    for (int r = 0; r < BOARD_SIZE; r++)
        for (int c = 0; c < BOARD_SIZE; c++) n += board[r][c] == symbol;
    return n;
}

static int starts_with(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

static int lowest_free_fd(void) {
    int fd = open("/dev/null", O_RDONLY);
    close(fd);
    return fd;
}

// Tạm tắt stderr khi gọi những nhánh lỗi có perror()
static int saved_stderr = -1;
static void quiet_stderr(int on) {
    fflush(stderr);
    if (on) {
        saved_stderr = dup(2);
        int nul = open("/dev/null", O_WRONLY);
        dup2(nul, 2); close(nul);
    } else {
        dup2(saved_stderr, 2); close(saved_stderr);
    }
}

// Nếu client bị treo thì kết thúc với mã lỗi thay vì chờ mãi
static void on_timeout(int sig) {
    (void)sig;
    static const char msg[] = "FAIL: quá thời gian, client_main có thể bị treo\n";
    if (saved_stderr != -1) dup2(saved_stderr, 2);
    if (write(2, msg, sizeof msg - 1) < 0) {}
    _exit(3);
}

// ===================================================================
// Nhóm A: hàm thuần và giao diện
// ===================================================================

static void test_is_help_command(void) {
    struct { const char *in; int want; } cases[] = {
        { "/help", 1 }, { "/help\n", 1 }, { "/help\r\n", 1 }, { "/help \t \n", 1 },
        { "", 0 }, { "\n", 0 }, { "/hel\n", 0 }, { "/helpx\n", 0 }, { "/HELP\n", 0 },
        { " /help\n", 0 }, { "help\n", 0 }, { "/help me\n", 0 }, { "LIST\n", 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int got = is_help_command(cases[i].in, (int)strlen(cases[i].in));
        if (got != cases[i].want) fprintf(stderr, "  is_help_command case %zu\n", i);
        CHECK(got == cases[i].want);
    }
    CHECK(is_help_command("/helpXYZ", 5) == 1);     // chỉ xét đúng `length` byte
}

static void test_print_help(void) {
    reset_client();
    print_help();
    const char *out = cap_text();
    // mọi lệnh trong PROTOCOL.md đều phải có mặt
    const char *commands[] = {
        "  REGISTER <username> <password> ", "  LOGIN <username> <password> ", "  LOGOUT ",
        "  LIST ", "  CHALLENGE <username> ", "  ACCEPT <invite_id> ", "  DENY <invite_id> ",
        "  CANCEL ", "  MOVE <row> <column> ", "  SURRENDER ", "  QUIT ", "  /help ",
    };
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        CHECK(strstr(out, commands[i]) != NULL);
}

static void test_board(void) {
    reset_client();
    memset(board, 'X', sizeof board);
    reset_board();
    CHECK(count_cells('.') == BOARD_SIZE * BOARD_SIZE);

    board[0][0] = 'X';
    board[2][7] = 'O';
    board[9][9] = 'X';
    my_turn = 1;
    print_board();
    const char *grid =
        "\n     0  1  2  3  4  5  6  7  8  9\n"
        "  0  X  .  .  .  .  .  .  .  .  .\n"
        "  1  .  .  .  .  .  .  .  .  .  .\n"
        "  2  .  .  .  .  .  .  .  O  .  .\n"
        "  3  .  .  .  .  .  .  .  .  .  .\n"
        "  4  .  .  .  .  .  .  .  .  .  .\n"
        "  5  .  .  .  .  .  .  .  .  .  .\n"
        "  6  .  .  .  .  .  .  .  .  .  .\n"
        "  7  .  .  .  .  .  .  .  .  .  .\n"
        "  8  .  .  .  .  .  .  .  .  .  .\n"
        "  9  .  .  .  .  .  .  .  .  .  X\n";
    char want[1024];
    snprintf(want, sizeof want, "%sYour turn\n", grid);
    CHECK_STR(cap_text(), want);

    my_turn = 0;
    cap_reset();
    print_board();
    snprintf(want, sizeof want, "%sOpponent turn\n", grid);
    CHECK_STR(cap_text(), want);
}

// ===================================================================
// Nhóm B: send_all
// ===================================================================

static void test_send_all(void) {
    int sv[2];
    char got[64];
    const char *msg = "CHALLENGE bob\n";
    int len = (int)strlen(msg);
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { CHECK(!"socketpair"); return; }

    // gửi một lần là xong
    reset_client();
    CHECK(send_all(sv[0], msg, len) == 0);
    CHECK(send_calls == 1);
    CHECK(recv(sv[1], got, sizeof got, 0) == len && memcmp(got, msg, len) == 0);

    // kernel chỉ nhận 3 byte mỗi lần → phải lặp và gửi đúng phần còn lại
    reset_client();
    send_limit = 3;
    CHECK(send_all(sv[0], msg, len) == 0);
    CHECK(send_calls == 5);                          // 14 byte = 3+3+3+3+2
    CHECK(recv(sv[1], got, sizeof got, 0) == len && memcmp(got, msg, len) == 0);

    // bị signal ngắt → gửi lại, không mất/không lặp dữ liệu
    reset_client();
    f_send = (Fault){ .times = 2, .ret = -1, .err = EINTR };
    CHECK(send_all(sv[0], msg, len) == 0);
    CHECK(send_calls == 3);
    CHECK(recv(sv[1], got, sizeof got, 0) == len && memcmp(got, msg, len) == 0);

    // send() trả 0 → coi là lỗi, không lặp vô hạn
    reset_client();
    f_send = (Fault){ .times = 1, .ret = 0, .err = 0 };
    CHECK(send_all(sv[0], msg, len) == -1);
    CHECK(send_calls == 1);

    // không có gì để gửi
    reset_client();
    CHECK(send_all(sv[0], msg, 0) == 0);
    CHECK(send_calls == 0);

    // đầu kia đã đóng → trả -1, và MSG_NOSIGNAL giúp tiến trình không chết vì SIGPIPE
    close(sv[1]);
    CHECK(send_all(sv[0], msg, len) == -1);
    CHECK(errno == EPIPE);
    close(sv[0]);
}

// ===================================================================
// Nhóm C: handle_server_data (ghép dòng từ luồng TCP)
// ===================================================================

static void test_handle_server_data(void) {
    // một lần recv chứa nhiều dòng
    reset_client();
    CHECK_STR(out_data("107 DENY_SUCCESS\n108 CANCEL_SUCCESS\n"),
              "You declined the invitation\nYour challenge has been cancelled\n");
    CHECK(line_length == 0);

    // một dòng bị chia thành nhiều lần recv: chưa có '\n' thì chưa in gì
    CHECK_STR(out_data("103 LOG"), "");
    CHECK(line_length == 7);
    CHECK_STR(out_data("OUT_SUCCESS"), "");
    CHECK_STR(out_data("\n303 INV"), "Logged out successfully\n");
    CHECK_STR(out_data("ITE_DENIED\n"), "Your challenge was declined\n");

    // từng byte một
    cap_reset();
    for (const char *p = "304 INVITE_ACCEPTED\n"; *p; p++) handle_server_data(p, 1);
    CHECK_STR(cap_text(), "Your challenge was accepted\n");

    // chỉ đọc đúng `length` byte (vùng heap vừa khít để ASan bắt được đọc lố)
    char *exact = malloc(4);
    memcpy(exact, "abc\n", 4);
    cap_reset();
    handle_server_data(exact, 4);
    free(exact);
    CHECK_STR(cap_text(), "abc\n");
    CHECK_STR(out_data(""), "");
}

static void test_handle_server_data_too_long(void) {
    // dòng dài hơn bộ đệm: cắt còn BUFFER-1 ký tự, không tràn, dòng sau vẫn đúng
    reset_client();
    char big[3001], want[BUFFER + 1];
    memset(big, 'a', 3000); big[3000] = '\0';
    CHECK_STR(out_data(big), "");
    CHECK(line_length == BUFFER - 1);
    memset(want, 'a', BUFFER - 1);
    strcpy(want + BUFFER - 1, "\n");
    CHECK_STR(out_data("\n"), want);
    CHECK_STR(out_data("106 ACCEPT_SUCCESS\n"), "You accepted the invitation\n");
}

// ===================================================================
// Nhóm D: handle_server_line (1xx và 3xx)
// ===================================================================

static void test_simple_messages(void) {
    struct { const char *in, *want; } cases[] = {
        { "101 REGISTER_SUCCESS",  "Registered successfully. You can log in now.\n" },
        { "103 LOGOUT_SUCCESS",    "Logged out successfully\n" },
        { "105 CHALLENGE_SENT 12", "Challenge sent. Waiting for a response...\nInvite ID  : 12\n" },
        { "106 ACCEPT_SUCCESS",    "You accepted the invitation\n" },
        { "107 DENY_SUCCESS",      "You declined the invitation\n" },
        { "108 CANCEL_SUCCESS",    "Your challenge has been cancelled\n" },
        { "110 SURRENDER_SUCCESS", "You surrendered\n" },
        { "111 QUIT_SUCCESS",      "Goodbye!\n" },
        { "301 NEW_INVITE 7 bob",  "You received a new challenge\nInvite ID  : 7\nFrom       : bob\n"
                                   "Type ACCEPT 7 or DENY 7 to respond\n" },
        { "302 INVITE_CANCELLED 7", "An invitation has been cancelled\nInvite ID  : 7\n" },
        { "303 INVITE_DENIED",     "Your challenge was declined\n" },
        { "304 INVITE_ACCEPTED",   "Your challenge was accepted\n" },
        { "309 SERVER_FULL",       "The server is full. Please try again later.\n" },
        // ngoài giao thức hoặc thiếu tham số → in nguyên văn
        { "",                      "\n" },
        { "hello world",           "hello world\n" },
        { "101 REGISTER_SUCCESS x", "101 REGISTER_SUCCESS x\n" },
        { "102 LOGIN_SUCCESS 5",   "102 LOGIN_SUCCESS 5\n" },
        { "105 CHALLENGE_SENT",    "105 CHALLENGE_SENT\n" },
        { "301 NEW_INVITE 7",      "301 NEW_INVITE 7\n" },
        { "302 INVITE_CANCELLED x", "302 INVITE_CANCELLED x\n" },
        { "305 NEW_MATCH 1 alice", "305 NEW_MATCH 1 alice\n" },
        { "307 OPPONENT_MOVED 1",  "307 OPPONENT_MOVED 1\n" },
    };
    reset_client();
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++)
        CHECK_STR(out_line(cases[i].in), cases[i].want);
    // các thông báo trên không được đụng tới bàn cờ hay lượt đi
    CHECK(count_cells('.') == BOARD_SIZE * BOARD_SIZE);
    CHECK(my_turn == 0);
}

static void test_login_success(void) {
    reset_client();
    strcpy(my_username, "old");
    strcpy(pending_username, "alice");
    CHECK_STR(out_line("102 LOGIN_SUCCESS 30 2"),
              "Logged in successfully\nUsername   : alice\nScore      : 30\nRank       : 2\n");
    CHECK_STR(my_username, "alice");

    // đăng nhập lỗi thì tên hiện tại giữ nguyên
    strcpy(pending_username, "bob");
    CHECK_STR(out_line("207 ACCOUNT_IN_USE"), "[Error]: ACCOUNT_IN_USE\n");
    CHECK_STR(my_username, "alice");
}

static void test_new_match(void) {
    // mình là username1 → cầm X, đi trước; bàn cờ của trận cũ phải được xoá
    reset_client();
    strcpy(my_username, "alice");
    my_symbol = 'O';
    memset(board, 'O', sizeof board);
    const char *out = out_line("305 NEW_MATCH 4 alice bob");
    const char *head = "\n===== NEW MATCH =====\nMatch ID   : 4\n"
                       "Player 1   : alice (X, moves first)\nPlayer 2   : bob (O)\n"
                       "You are    : X\n";
    CHECK(starts_with(out, head));
    CHECK(strstr(out, "\nYour turn\n") != NULL);
    CHECK(my_symbol == 'X' && my_turn == 1);
    CHECK(count_cells('.') == BOARD_SIZE * BOARD_SIZE);

    // mình là username2 → cầm O, đi sau
    strcpy(my_username, "bob");
    out = out_line("305 NEW_MATCH 5 alice bob");
    CHECK(strstr(out, "You are    : O\n") != NULL);
    CHECK(strstr(out, "\nOpponent turn\n") != NULL);
    CHECK(my_symbol == 'O' && my_turn == 0);
}

static void test_moves(void) {
    // nước đi của mình: dùng toạ độ đã lưu khi gửi lệnh MOVE
    reset_client();
    my_turn = 1;
    last_row = 3; last_col = 4;
    const char *out = out_line("109 MOVE_SUCCESS");
    CHECK(starts_with(out, "You moved\nRow        : 3\nColumn     : 4\n"));
    CHECK(strstr(out, "\n  3  .  .  .  .  X  .  .  .  .  .\n") != NULL);
    CHECK(strstr(out, "\nOpponent turn\n") != NULL);
    CHECK(board[3][4] == 'X' && my_turn == 0);

    // nước đi của đối thủ: quân ngược với quân của mình
    out = out_line("307 OPPONENT_MOVED 9 0");
    CHECK(starts_with(out, "Opponent moved\nRow        : 9\nColumn     : 0\n"));
    CHECK(strstr(out, "\nYour turn\n") != NULL);
    CHECK(board[9][0] == 'O' && my_turn == 1);
    CHECK(count_cells('X') == 1 && count_cells('O') == 1);

    // khi mình cầm O
    reset_client();
    my_symbol = 'O';
    out_line("307 OPPONENT_MOVED 0 9");
    CHECK(board[0][9] == 'X' && my_turn == 1);
    out_line("109 MOVE_SUCCESS");
    CHECK(board[0][0] == 'O' && my_turn == 0);

    // toạ độ ngoài bàn cờ: không ghi ra ngoài mảng, không đổi lượt, in nguyên văn
    const char *bad[] = { "307 OPPONENT_MOVED -1 0", "307 OPPONENT_MOVED 10 0",
                          "307 OPPONENT_MOVED 0 -1", "307 OPPONENT_MOVED 0 10" };
    reset_client();
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        char want[64];
        snprintf(want, sizeof want, "%s\n", bad[i]);
        CHECK_STR(out_line(bad[i]), want);
    }
    CHECK(count_cells('.') == BOARD_SIZE * BOARD_SIZE);
    CHECK(my_turn == 0);
}

// ===================================================================
// Nhóm E: handle_error
// ===================================================================

static void test_handle_error(void) {
    const char *errors[] = {        // toàn bộ mã lỗi trong PROTOCOL.md
        "200 USERNAME_IN_USE", "201 INVALID_USERNAME", "202 INVALID_PASSWORD", "203 SYNTAX_ERROR",
        "204 UNKNOWN_COMMAND", "205 WRONG_USERNAME_OR_PASSWORD", "206 ALREADY_LOGGED_IN",
        "207 ACCOUNT_IN_USE", "208 SELF_CHALLENGE", "209 NOT_AUTHENTICATED", "210 ALREADY_IN_GAME",
        "211 PLAYER_OFFLINE", "212 UNKNOWN_USERNAME", "213 RANK_INVALID", "214 ALREADY_INVITING",
        "215 PLAYER_NOT_FREE", "216 UNKNOWN_INVITE", "217 SERVER_INVITE_FULL", "218 NOT_INVITING",
        "219 NOT_INGAME", "220 NOT_IN_TURN", "221 INVALID_MOVE", "222 CANNOT_CANCEL",
        "223 NOT_INVITE_RECEIVER", "227 MESSAGE_TOO_LONG", "999 UNKNOWN_ERROR",
    };
    char want[128];
    reset_client();
    for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) {
        snprintf(want, sizeof want, "[Error]: %s\n", errors[i] + 4);
        CHECK_STR(out_line(errors[i]), want);       // qua handle_server_line: chỉ in đúng 1 lần
    }

    cap_reset();
    CHECK(handle_error("299 X") == 1);               // biên trên
    CHECK_STR(cap_text(), "[Error]: X\n");
    cap_reset();
    CHECK(handle_error("199 X") == 0);
    CHECK(handle_error("300 X") == 0);
    CHECK(handle_error("998 X") == 0);
    CHECK(handle_error("1000 X") == 0);
    CHECK(handle_error("204") == 0);                 // thiếu nội dung
    CHECK(handle_error("abc 204") == 0);
    CHECK(handle_error("") == 0);
    CHECK_STR(cap_text(), "");                       // trả 0 thì không được in gì
}

// ===================================================================
// Nhóm F: handle_list
// ===================================================================

static void test_handle_list(void) {
    reset_client();
    CHECK_STR(out_line("104 LIST_SUCCESS 0"), "Available players: 0\n");
    CHECK(list_left == 0);

    CHECK_STR(out_data("104 LIST_SUCCESS 2\nplayer1 3 30\nplayer2 5 24\n"),
              "Available players: 2\n"
              "  Username : player1 | Rank: 3 | Score: 30\n"
              "  Username : player2 | Rank: 5 | Score: 24\n");
    CHECK(list_left == 0);
    // đã đủ số dòng: dòng cùng dạng không còn được coi là người chơi
    CHECK_STR(out_line("player3 7 18"), "player3 7 18\n");

    // lời mời chen vào giữa danh sách: xử lý bình thường, không bị tính là 1 người chơi
    CHECK_STR(out_data("104 LIST_SUCCESS 1\n301 NEW_INVITE 3 bob\nplayer1 1 9\n"),
              "Available players: 1\n"
              "You received a new challenge\nInvite ID  : 3\nFrom       : bob\n"
              "Type ACCEPT 3 or DENY 3 to respond\n"
              "  Username : player1 | Rank: 1 | Score: 9\n");
    CHECK(list_left == 0);

    // tên người chơi toàn chữ số không bị nhầm thành mã lỗi
    CHECK_STR(out_data("104 LIST_SUCCESS 1\n204 1 0\n"),
              "Available players: 1\n  Username : 204 | Rank: 1 | Score: 0\n");

    cap_reset();
    CHECK(handle_list("104 LIST_SUCCESS") == 0);
    CHECK(handle_list("103 LOGOUT_SUCCESS") == 0);
    CHECK_STR(cap_text(), "");
}

// ===================================================================
// Nhóm G: handle_match_end
// ===================================================================

#define T1 "2026/01/02-03:04:05PM"
#define T2 "2026/01/02-03:14:05PM"

static void test_match_end_win(void) {
    const char *msg = "308 MATCH_END " T1 " " T2 " 2 alice FIVE\n"
                      "alice 10.0.0.1 33\nbob 10.0.0.2 27\n"
                      "1 alice 5 5\n2 bob 0 9\n"
                      "103 LOGOUT_SUCCESS\n";       // thông báo ngay sau 308
    const char *want =
        "\n===== MATCH END =====\nResult     : You win\nWinner     : alice\nReason     : FIVE\n"
        "Start time : " T1 "\nEnd time   : " T2 "\nTotal moves: 2\n"
        "Player 1   : alice (X)\n  IP       : 10.0.0.1\n  New score: 33\n"
        "Player 2   : bob (O)\n  IP       : 10.0.0.2\n  New score: 27\n"
        "Moves:\n"
        "  Move 1: alice -> row 5, column 5\n"
        "  Move 2: bob -> row 0, column 9\n"
        "Logged out successfully\n";
    reset_client();
    strcpy(my_username, "alice");
    my_turn = 1;
    CHECK_STR(out_data(msg), want);
    CHECK(my_turn == 0);
    CHECK(players_left == 0 && moves_left == 0);

    // cùng thông báo nhưng bị TCP cắt ở mọi vị trí → kết quả không đổi
    int len = (int)strlen(msg), same = 1;
    for (int cut = 1; cut < len; cut++) {
        cap_reset();
        handle_server_data(msg, cut);
        handle_server_data(msg + cut, len - cut);
        if (strcmp(cap_text(), want) != 0) same = 0;
    }
    CHECK(same);
}

static void test_match_end_lose_draw(void) {
    // thua, chưa có nước đi nào → không in tiêu đề "Moves:"
    reset_client();
    strcpy(my_username, "bob");
    const char *out = out_data("308 MATCH_END " T1 " " T2 " 0 alice SURRENDER\n"
                               "alice 10.0.0.1 3\nbob 10.0.0.2 0\n");
    CHECK(strstr(out, "Result     : You lose\nWinner     : alice\nReason     : SURRENDER\n") != NULL);
    CHECK(strstr(out, "Total moves: 0\n") != NULL);
    CHECK(strstr(out, "Moves:\n") == NULL);
    CHECK(players_left == 0 && moves_left == 0);

    // hoà: server gửi "-" thay cho tên người thắng
    out = out_line("308 MATCH_END " T1 " " T2 " 100 - DRAW");
    CHECK(strstr(out, "Result     : Draw\nReason     : DRAW\n") != NULL);
    CHECK(strstr(out, "Winner") == NULL);
    CHECK(players_left == 2 && moves_left == 100);
}

static void test_match_end_malformed(void) {
    // dòng con sai mẫu: bỏ qua, vẫn đếm đủ số dòng để không lệch với thông báo sau
    reset_client();
    out_line("308 MATCH_END " T1 " " T2 " 2 - DRAW");
    CHECK_STR(out_line("alice"), "");
    CHECK_STR(out_line("bob 10.0.0.2 0"),
              "Player 2   : bob (O)\n  IP       : 10.0.0.2\n  New score: 0\nMoves:\n");
    CHECK_STR(out_line("1 alice x y"), "");
    CHECK_STR(out_line("2 bob 1 1"), "  Move 2: bob -> row 1, column 1\n");
    CHECK_STR(out_line("106 ACCEPT_SUCCESS"), "You accepted the invitation\n");

    // dòng đầu thiếu trường → không phải MATCH_END
    cap_reset();
    CHECK(handle_match_end("308 MATCH_END " T1 " " T2 " 2 alice") == 0);
    CHECK(handle_match_end("307 OPPONENT_MOVED 1 1") == 0);
    CHECK(players_left == 0 && moves_left == 0);
    CHECK_STR(cap_text(), "");
}

// ===================================================================
// Nhóm H: client_main chạy thật trong một thread, nói chuyện với server giả
// ===================================================================

static pthread_t client_thread;
static int client_ret;
static int srv = -1;                    // socket phía server giả
static int kbd = -1;                    // đầu ghi của pipe đóng vai bàn phím

static void *client_thread_fn(void *arg) { (void)arg; client_ret = client_main(); return NULL; }

// Gọi sau reset_client() và sau khi đã đặt lỗi giả (nếu có)
static void start_client(void) {
    int p[2];
    if (pipe(p) != 0) { perror("pipe"); exit(2); }
    dup2(p[0], STDIN_FILENO); close(p[0]);
    kbd = p[1];

    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof a;
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || listen(l, 1) != 0) { perror("listen"); exit(2); }
    getsockname(l, (struct sockaddr *)&a, &len);
    fake_port = ntohs(a.sin_port);

    client_ret = -1;
    pthread_create(&client_thread, NULL, client_thread_fn, NULL);
    srv = accept(l, NULL, NULL);
    close(l);
    struct timeval tv = { .tv_sec = 2 };
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

static int join_client(void) {          // chờ client_main kết thúc, trả về mã thoát của nó
    pthread_join(client_thread, NULL);
    return client_ret;
}
static void close_fake_ends(void) {
    if (srv != -1) close(srv);
    if (kbd != -1) close(kbd);
    srv = kbd = -1;
}
static int stop_client(void) {          // server đóng kết nối → client tự thoát
    close(srv); srv = -1;
    int r = join_client();
    close_fake_ends();
    return r;
}

static void type(const char *s) { if (write(kbd, s, strlen(s)) < 0) perror("write kbd"); }
static void reply(const char *s) { send(srv, s, strlen(s), MSG_NOSIGNAL); }

static const char *srv_line(void) {     // 1 dòng server giả nhận được; "" nếu EOF/hết giờ
    static char buf[2048]; int n = 0;
    while (n < (int)sizeof buf - 1 && recv(srv, buf + n, 1, 0) == 1)
        if (buf[n++] == '\n') break;
    buf[n] = '\0';
    return buf;
}
static int srv_silent(void) {           // xác nhận client KHÔNG gửi gì
    struct pollfd p = { .fd = srv, .events = POLLIN };
    return poll(&p, 1, 100) == 0;
}
static int srv_eof(void) { char c; return recv(srv, &c, 1, 0) == 0; }

// Chờ tới khi stdout của client chứa `s`. Không fflush hộ, nên cũng kiểm tra client có tự fflush.
static int wait_output(const char *s) {
    for (int k = 0; k < 400; k++) {
        if (strstr(cap_read(), s)) return 1;
        usleep(5000);
    }
    return 0;
}

#define BANNER "Connected to Server!\nType /help for available commands.\n> "
#define CLR "\r\033[2K"                 // xoá dòng nhắc lệnh trước khi in thông báo của server

static void test_main_startup_errors(void) {
    // socket() lỗi
    reset_client();
    f_socket = (Fault){ .times = 1, .ret = -1, .err = EMFILE };
    quiet_stderr(1);
    int r = client_main();
    quiet_stderr(0);
    CHECK(r == 1);
    CHECK(asked_addr.sin_port == 0);                 // không được thử connect

    // server chưa chạy: lấy một cổng trống rồi đóng lại để chắc chắn không ai lắng nghe
    reset_client();
    int l = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    socklen_t len = sizeof a;
    CHECK(bind(l, (struct sockaddr *)&a, sizeof a) == 0);
    getsockname(l, (struct sockaddr *)&a, &len);
    fake_port = ntohs(a.sin_port);
    close(l);
    quiet_stderr(1);
    int before = lowest_free_fd();                   // đo sau khi quiet_stderr đã chiếm fd của nó
    r = client_main();
    int after = lowest_free_fd();
    quiet_stderr(0);
    CHECK(r == 1);
    CHECK(after == before);                          // socket đã được đóng
    CHECK(asked_addr.sin_family == AF_INET && ntohs(asked_addr.sin_port) == 8080);
    CHECK(ntohl(asked_addr.sin_addr.s_addr) == INADDR_LOOPBACK);
    CHECK_STR(cap_text(), "");                       // không báo "Connected" khi chưa kết nối được
}

static void test_main_session(void) {
    reset_client();
    start_client();
    CHECK(wait_output(BANNER));

    // /help xử lý tại chỗ, không gửi lên server và không khoá bàn phím
    type("/help\n");
    CHECK(wait_output("Display this help message\n> "));
    CHECK(srv_silent());

    type("LOGIN alice pw\n");
    CHECK_STR(srv_line(), "LOGIN alice pw\n");
    // đang chờ phản hồi: lệnh gõ tiếp chưa được gửi
    type("MOVE 3 4\n");
    CHECK(srv_silent());
    reply("102 LOGIN_SUCCESS 0 1\n305 NEW_MATCH 1 alice bob\n");
    CHECK_STR(srv_line(), "MOVE 3 4\n");             // có phản hồi → bàn phím mở lại
    reply("109 MOVE_SUCCESS\n");
    CHECK(wait_output("You moved\nRow        : 3\nColumn     : 4\n"));

    // toạ độ ngoài bàn cờ vẫn gửi để server báo lỗi, nhưng không ghi đè nước đi đã lưu
    const char *bad[] = { "MOVE -1 0\n", "MOVE 10 0\n", "MOVE 0 -1\n", "MOVE 0 10\n", "MOVE 1\n" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        type(bad[i]);
        CHECK_STR(srv_line(), bad[i]);
        reply("221 INVALID_MOVE\n");
    }

    // thông báo đến khi người dùng không gõ gì
    reply("307 OPPONENT_MOVED 0 0\n");
    CHECK(wait_output("Opponent moved\n"));

    CHECK(stop_client() == 0);
    CHECK_STR(my_username, "alice");
    CHECK(last_row == 3 && last_col == 4);
    CHECK(board[3][4] == 'X' && board[0][0] == 'O');
    CHECK(tcflush_calls >= 3 && tcflush_wrong_args == 0);
    const char *out = cap_text(), *tail = "\nServer disconnected!\n";
    CHECK(strstr(out, CLR "Logged in successfully\nUsername   : alice\n") != NULL);
    CHECK(strstr(out, "[Error]: INVALID_MOVE\n> ") != NULL);
    CHECK(strlen(out) > strlen(tail) && strcmp(out + strlen(out) - strlen(tail), tail) == 0);
}

static void test_main_long_username(void) {
    // tên 40 ký tự: bản lưu bị cắt còn 31 ký tự, không tràn pending_username
    reset_client();
    start_client();
    type("LOGIN aaaaaaaaaabbbbbbbbbbccccccccccdddddddddd pw\n");
    CHECK_STR(srv_line(), "LOGIN aaaaaaaaaabbbbbbbbbbccccccccccdddddddddd pw\n");
    CHECK(stop_client() == 0);
    CHECK_STR(pending_username, "aaaaaaaaaabbbbbbbbbbccccccccccd");
}

static void test_main_long_input(void) {
    // Dòng dài hơn một lần read() (BUFFER-1 = 1023 byte, tính cả '\n') phải được gửi trọn vẹn.
    // Nếu client ngừng đọc bàn phím khi mới gửi nửa dòng thì server chờ '\n', client chờ
    // phản hồi → cả hai chờ nhau mãi (client bị treo).
    int lengths[] = { 1022, 1023, 1500 };            // 1022 + '\n' vừa đủ một lần read()
    for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
        int n = lengths[i];
        char text[1600];
        memset(text, 'A', n);
        strcpy(text + n, "\n");
        reset_client();
        start_client();
        type(text);
        const char *got = srv_line();                // như server thật: đọc tới '\n', chờ tối đa 2 giây
        int complete = strcmp(got, text) == 0;
        if (!complete)
            fprintf(stderr, "  [treo] dòng %d ký tự: server chỉ nhận được %zu/%d byte, chưa có '\\n'\n",
                    n, strlen(got), n + 1);
        CHECK(complete);
        if (complete) {                              // có phản hồi thì gõ lệnh tiếp được
            reply("204 UNKNOWN_COMMAND\n");
            type("LIST\n");
            CHECK_STR(srv_line(), "LIST\n");
        }
        CHECK(stop_client() == 0);
    }
}

static void test_main_stdin_eof(void) {
    // Ctrl+D: đóng chiều gửi nhưng vẫn nhận và in phản hồi, không in dấu nhắc nữa
    reset_client();
    start_client();
    CHECK(wait_output(BANNER));
    close(kbd); kbd = -1;
    CHECK(srv_eof());
    reply("110 SURRENDER_SUCCESS\n");
    CHECK(wait_output("You surrendered\n"));
    CHECK(stop_client() == 0);
    CHECK_STR(cap_text(), BANNER "You surrendered\n\nServer disconnected!\n");
    CHECK(tcflush_calls == 0);
}

static void test_main_eintr(void) {
    // select/read/recv/send bị signal ngắt → thử lại, người dùng không thấy gì khác thường
    reset_client();
    Fault eintr = { .times = 2, .ret = -1, .err = EINTR };
    f_select = f_read = f_recv = f_send = eintr;
    start_client();
    type("REGISTER bob pw\n");
    CHECK_STR(srv_line(), "REGISTER bob pw\n");
    reply("101 REGISTER_SUCCESS\n");
    CHECK(wait_output("log in now.\n> "));
    CHECK(stop_client() == 0);
    CHECK(f_select.times == 0 && f_read.times == 0 && f_recv.times == 0 && f_send.times == 0);
    CHECK_STR(cap_text(), BANNER CLR "Registered successfully. You can log in now.\n> "
                          "\nServer disconnected!\n");
}

static void test_main_io_errors(void) {
    // lỗi không phục hồi được → báo lỗi, đóng socket, trả 1
    struct { const char *name; Fault *fault; int err; const char *typed, *sent_by_server; } cases[] = {
        { "select", &f_select, EBADF,      NULL,     NULL },
        { "read",   &f_read,   EIO,        "LIST\n", NULL },
        { "send",   &f_send,   EPIPE,      "LIST\n", NULL },
        { "recv",   &f_recv,   ECONNRESET, NULL,     "111 QUIT_SUCCESS\n" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        reset_client();
        *cases[i].fault = (Fault){ .times = 1, .ret = -1, .err = cases[i].err };
        quiet_stderr(1);
        start_client();
        if (cases[i].typed) type(cases[i].typed);
        if (cases[i].sent_by_server) reply(cases[i].sent_by_server);
        int r = join_client();
        quiet_stderr(0);
        if (r != 1) fprintf(stderr, "  client_main: lỗi %s trả về %d\n", cases[i].name, r);
        CHECK(r == 1);
        char c;
        // socket đã đóng: EOF, hoặc RST nếu còn dữ liệu client chưa đọc
        ssize_t n = recv(srv, &c, 1, 0);
        CHECK(n == 0 || (n < 0 && errno == ECONNRESET));
        CHECK_STR(cap_text(), BANNER);
        close_fake_ends();
    }
}

// ===================================================================

int main(void) {
    signal(SIGALRM, on_timeout);
    alarm(60);

    // stdout của client được hứng vào file tạm (đã unlink) để so sánh
    char path[] = "/tmp/caro_client_test_XXXXXX";
    int tmp = mkstemp(path);
    if (tmp == -1) { perror("mkstemp"); return 2; }
    int out = open(path, O_WRONLY | O_APPEND);       // O_APPEND: ghi đúng chỗ sau khi truncate
    unlink(path);
    if (out == -1) { perror("open"); return 2; }
    cap_fd = tmp;
    fflush(stdout);
    int saved_stdout = dup(1);
    dup2(out, 1); close(out);

    // Nhóm A
    test_is_help_command();
    test_print_help();
    test_board();
    // Nhóm B
    test_send_all();
    // Nhóm C
    test_handle_server_data();
    test_handle_server_data_too_long();
    // Nhóm D
    test_simple_messages();
    test_login_success();
    test_new_match();
    test_moves();
    // Nhóm E
    test_handle_error();
    // Nhóm F
    test_handle_list();
    // Nhóm G
    test_match_end_win();
    test_match_end_lose_draw();
    test_match_end_malformed();
    // Nhóm H
    test_main_startup_errors();
    test_main_session();
    test_main_long_username();
    test_main_long_input();
    test_main_stdin_eof();
    test_main_eintr();
    test_main_io_errors();

    cap_reset();
    dup2(saved_stdout, 1); close(saved_stdout);
    close(cap_fd);
    printf("%d passed, %d failed\n", passed, failed);
    return failed != 0;
}
