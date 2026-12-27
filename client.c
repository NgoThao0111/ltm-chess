#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <termios.h>
#include <string.h>

#define PORT 8080
#define BUFFER 1024
#define BOARD_SIZE 10
#define NAME_LEN 32             // độ dài tối đa của username/password

typedef enum {
    CONNECTED,
    FREE,
    INVITING,
    INGAME
} ClientState;

int send_all(int fd, const char *data, int length);
void handle_server_data(const char *data, int length);
void handle_server_line(const char *line);
int is_help_command(const char *input, int length);
void print_help(void);
void reset_board(void);
void print_board(void);
int handle_match_end(const char *line);
int handle_list(const char *line);
int handle_error(const char *line);

char board[BOARD_SIZE][BOARD_SIZE];
char my_symbol = 'X';
int my_turn = 0;
// Lưu bước đi cuối cùng của người chơi, để khi nhận được phản hồi từ server, biết vị trí nào cần đánh dấu trên bàn cờ.
int last_row = 0;
int last_col = 0;  
// Lưu lại dữ liệu đã nhận từ server nhưng chưa xử lý xong cho đến khi gặp '\n' mới thôi.
char line[BUFFER];
int line_length = 0;
// cần 2 username vì cần lưu lại tên vừa gửi trong LOGIN, chờ server xác nhận
char my_username[NAME_LEN] = "";
char pending_username[NAME_LEN] = "";  
// Lưu lại số dòng người chơi và số lượt đi còn lại chưa đọc từ thông báo MATCH_END của server
int moves_left = 0;
int players_left = 0;
// Lưu lại số dòng người chơi còn lại chưa đọc từ phản hồi LIST_SUCCESS của server
int list_left = 0;

int main(void) {
    int client_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client_socket == -1) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    if (connect(client_socket, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("connect");
        close(client_socket);
        return 1;
    }

    char buffer[BUFFER];
    int keyboard_open = 1;
    int waiting_response = 0;
    printf("Connected to Server!\n");
    printf("Type /help for available commands.\n");
    printf("> ");
    fflush(stdout);

    while (1) {
        memset(buffer, 0, sizeof(buffer));
        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(client_socket, &read_fds);

        if (keyboard_open && !waiting_response) {
            FD_SET(STDIN_FILENO, &read_fds);
        }

        int max_fd = client_socket > STDIN_FILENO ? client_socket : STDIN_FILENO;

        if (select(max_fd + 1, &read_fds, NULL, NULL, NULL) == -1) {
            if (errno == EINTR) continue;
            perror("select");
            close(client_socket);
            return 1;
        }

        // Nếu client_socket vừa có sự kiện đọc, tức là server gửi dữ liệu đến.
        // Nhận và in dữ liệu bất cứ khi nào server gửi đến.
        if (FD_ISSET(client_socket, &read_fds)) {
            int received = recv(client_socket, buffer, sizeof(buffer), 0);

            if (received == 0) {
                printf("\nServer disconnected!\n");
                fflush(stdout);
                break;
            }

            if (received < 0) {
                if (errno == EINTR) continue;
                perror("recv");
                close(client_socket);
                return 1;
            }
            if (keyboard_open) {
                tcflush(STDIN_FILENO, TCIFLUSH);
                printf("\r\033[2K");
            }
            handle_server_data(buffer, received);
            waiting_response = 0;

            if (keyboard_open) {
                printf("> ");
            }

            fflush(stdout);
            continue;
        }

        // Đọc lệnh từ bàn phím và gửi lên server.
        if (keyboard_open && FD_ISSET(STDIN_FILENO, &read_fds)) {
            // Dùng read() sẽ đọc từng byte một, thay vì fgets() đọc cho đến khi gặp '\n', giúp tránh tràn bộ đệm.
            int length = read(STDIN_FILENO, buffer, sizeof(buffer) - 1);

            if (length == 0) {
                // Hết đầu vào: ngừng gửi nhưng vẫn nhận phản hồi.
                keyboard_open = 0;
                shutdown(client_socket, SHUT_WR);
            } else if (length < 0) {
                if (errno == EINTR) continue;
                perror("read");
                close(client_socket);
                return 1;
            } else if(is_help_command(buffer, length)) {
                print_help();
                printf("> ");
                fflush(stdout);
            }
            else if (send_all(client_socket, buffer, length) == -1) {
                perror("send");
                close(client_socket);
                return 1;
            }
            else {
                int row, col;
                if (sscanf(buffer, "MOVE %d %d", &row, &col) == 2 &&
                    row >= 0 && row < BOARD_SIZE && col >= 0 && col < BOARD_SIZE) {
                    last_row = row;
                    last_col = col;
                }
                sscanf(buffer, "LOGIN %31s", pending_username);
                // vì server đợi đến khi đọc được \n mới tính là hết request, nên chỉ bắt client đợi sau khi gửi xong lệnh có \n, còn những lệnh khác thì vẫn gửi bình thường.
                if (strchr(buffer, '\n')) {
                    waiting_response = 1;
                }
            }
        }
    }

    close(client_socket);
    return 0;
}

int send_all(int fd, const char *data, int length) {
    while (length > 0) {
        int sent = send(fd, data, length, MSG_NOSIGNAL);

        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;

        data += sent;
        length -= (size_t)sent;
    }
    return 0;
}

void handle_server_data(const char *data, int length) {
    for (int i = 0; i < length; i++) {
        if (data[i] == '\n') {
            line[line_length] = '\0';
            handle_server_line(line);
            line_length = 0;
        } else if (line_length < BUFFER - 1) {
            line[line_length++] = data[i];
        }
    }
}

void handle_server_line(const char *line) {
    int row, column;
    int score, rank;
    int match_id;
    int invite_id;
    char first_player[NAME_LEN];
    char second_player[NAME_LEN];
    char username[NAME_LEN];

    // Các dòng dữ liệu của MATCH_END và LIST không có mã code ở đầu, nên phải kiểm tra trước
    if (handle_match_end(line)) return;
    if (handle_list(line)) return;
    if (handle_error(line)) return;


    if (strcmp(line, "101 REGISTER_SUCCESS") == 0) {
        printf("Registered successfully. You can log in now.\n");
    } else if (sscanf(line, "102 LOGIN_SUCCESS %d %d", &score, &rank) == 2) {
        strcpy(my_username, pending_username);
        printf("Logged in successfully\n");
        printf("Username   : %s\n", my_username);
        printf("Score      : %d\n", score);
        printf("Rank       : %d\n", rank);
    } else if (strcmp(line, "103 LOGOUT_SUCCESS") == 0) {
        printf("Logged out successfully\n");
    } else if (sscanf(line, "105 CHALLENGE_SENT %d", &invite_id) == 1) {
        printf("Challenge sent. Waiting for a response...\n");
        printf("Invite ID  : %d\n", invite_id);
    } else if (strcmp(line, "106 ACCEPT_SUCCESS") == 0) {
        printf("You accepted the invitation\n");
    } else if (strcmp(line, "107 DENY_SUCCESS") == 0) {
        printf("You declined the invitation\n");
    } else if (strcmp(line, "108 CANCEL_SUCCESS") == 0) {
        printf("Your challenge has been cancelled\n");
    } else if (strcmp(line, "109 MOVE_SUCCESS") == 0) {
        // Server không gửi lại tọa độ, nên dùng nước đi đã lưu khi gửi lệnh MOVE
        board[last_row][last_col] = my_symbol;
        my_turn = 0;
        printf("You moved\n");
        printf("Row        : %d\n", last_row);
        printf("Column     : %d\n", last_col);
        print_board();
    } else if (strcmp(line, "110 SURRENDER_SUCCESS") == 0) {
        printf("You surrendered\n");
    } else if (strcmp(line, "111 QUIT_SUCCESS") == 0) {
        printf("Goodbye!\n");
    }
    // 3xx: thông báo sự kiện
    else if (sscanf(line, "301 NEW_INVITE %d %31s", &invite_id, username) == 2) {
        printf("You received a new challenge\n");
        printf("Invite ID  : %d\n", invite_id);
        printf("From       : %s\n", username);
        printf("Type ACCEPT %d or DENY %d to respond\n", invite_id, invite_id);
    } else if (sscanf(line, "302 INVITE_CANCELLED %d", &invite_id) == 1) {
        printf("An invitation has been cancelled\n");
        printf("Invite ID  : %d\n", invite_id);
    } else if (strcmp(line, "303 INVITE_DENIED") == 0) {
        printf("Your challenge was declined\n");
    } else if (strcmp(line, "304 INVITE_ACCEPTED") == 0) {
        printf("Your challenge was accepted\n");
    } else if (sscanf(line, "305 NEW_MATCH %d %31s %31s", &match_id, first_player, second_player) == 3) {
        // username1 cầm X và đi trước
        my_turn = (strcmp(first_player, my_username) == 0);
        my_symbol = my_turn ? 'X' : 'O';
        printf("\n===== NEW MATCH =====\n");
        printf("Match ID   : %d\n", match_id);
        printf("Player 1   : %s (X, moves first)\n", first_player);
        printf("Player 2   : %s (O)\n", second_player);
        printf("You are    : %c\n", my_symbol);
        reset_board();
        print_board();
    } else if (sscanf(line, "307 OPPONENT_MOVED %d %d", &row, &column) == 2 &&
               row >= 0 && row < BOARD_SIZE && column >= 0 && column < BOARD_SIZE) {
        board[row][column] = (my_symbol == 'X') ? 'O' : 'X';
        my_turn = 1;
        printf("Opponent moved\n");
        printf("Row        : %d\n", row);
        printf("Column     : %d\n", column);
        print_board();
    } else if (strcmp(line, "309 SERVER_FULL") == 0) {
        printf("The server is full. Please try again later.\n");
    } else {
        // Thông báo không có trong giao thức: in nguyên văn để không bị mất
        printf("%s\n", line);
    }
}

int is_help_command(const char *input, int length) {
    // Loại bỏ các ký tự khoảng trắng và ký tự xuống dòng ở cuối chuỗi input
    while (length > 0 && strchr(" \t\r\n", input[length - 1]) != NULL) {
        length--;
    }
    return length == strlen("/help") && memcmp(input, "/help", length) == 0;
}

void print_help(void) {
    printf(
        "Not logged in:\n"
        "  REGISTER <username> <password>   Register a new account\n"
        "  LOGIN <username> <password>      Log in to an account\n"
        "Logged in, available:\n"
        "  LOGOUT                           Log out\n"
        "  LIST                             List available players\n"
        "  CHALLENGE <username>             Send a game challenge\n"
        "  ACCEPT <invite_id>               Accept an invitation\n"
        "  DENY <invite_id>                 Decline an invitation\n"
        "Waiting for a challenge response:\n"
        "  CANCEL                           Cancel the pending challenge\n"
        "In game:\n"
        "  MOVE <row> <column>              Make a move at (row, column)\n"
        "  SURRENDER                        Surrender the game\n"
        "Available at all times:\n"
        "  QUIT                             Exit the application\n"
        "  /help                            Display this help message\n"
    );
}

// Trả về 1 nếu dòng này là thông báo lỗi (2xx hoặc 999), 0 nếu không
int handle_error(const char *line) {
    int code;
    char message[64];

    if (sscanf(line, "%d %63s", &code, message) != 2) return 0;
    if ((code < 200 || code > 299) && code != 999) return 0;

    printf("[Error]: %s\n", message);
    return 1;
}

// Trả về 1 nếu dòng này thuộc phản hồi LIST_SUCCESS, 0 nếu không
int handle_list(const char *line) {
    char username[NAME_LEN];
    int count, rank, score;

    // Dòng người chơi: <username> <rank> <score>
    // Thông báo khác (ví dụ 301) có thể chen vào giữa danh sách, dòng đó không khớp mẫu nên được xử lý như bình thường
    if (list_left > 0 && sscanf(line, "%31s %d %d", username, &rank, &score) == 3) {
        printf("  Username : %s | Rank: %d | Score: %d\n", username, rank, score);
        list_left--;
        return 1;
    }

    // Dòng đầu: 104 LIST_SUCCESS <number_of_players>
    if (sscanf(line, "104 LIST_SUCCESS %d", &count) != 1) return 0;

    printf("Available players: %d\n", count);
    list_left = count;
    return 1;
}

void reset_board(void) {
    for (int i = 0; i < BOARD_SIZE; i++) {
        for (int j = 0; j < BOARD_SIZE; j++) {
            board[i][j] = '.';
        }
    }
}

void print_board(void) {
    printf("\n   ");
    // In các số cột từ 0 đến BOARD_SIZE - 1.
    for (int c = 0; c < BOARD_SIZE; c++) printf("%3d", c);
    printf("\n");
    // in các hàng và ký hiệu trên bàn cờ
    for (int r = 0; r < BOARD_SIZE; r++) {
        printf("%3d", r);
        for (int c = 0; c < BOARD_SIZE; c++) printf("%3c", board[r][c]);
        printf("\n");
    }
    printf("%s\n", my_turn ? "Your turn" : "Opponent turn");
}

// Trả về 1 nếu dòng này thuộc phản hồi MATCH_END, 0 nếu không
int handle_match_end(const char *line) {
    char start_time[32], end_time[32], winner[NAME_LEN], reason[32];
    char username[NAME_LEN], ip[46];
    int move_count, score, move_id, row, column;

    // Dòng người chơi: <username> <ip_address> <score>
    if (players_left > 0) {
        if (sscanf(line, "%31s %45s %d", username, ip, &score) == 3) {
            printf("Player %d   : %s (%c)\n", 3 - players_left, username, players_left == 2 ? 'X' : 'O');
            printf("  IP       : %s\n", ip);
            printf("  New score: %d\n", score);
        }
        players_left--;
        if (players_left == 0 && moves_left > 0) printf("Moves:\n");
        return 1;
    }

    // Dòng nước đi: <move_id> <username> <row> <col>
    if (moves_left > 0) {
        if (sscanf(line, "%d %31s %d %d", &move_id, username, &row, &column) == 4) {
            printf("  Move %d: %s -> row %d, column %d\n", move_id, username, row, column);
        }
        moves_left--;
        return 1;
    }

    // Dòng đầu: không đọc đủ 5 giá trị thì không phải MATCH_END
    if (sscanf(line, "308 MATCH_END %31s %31s %d %31s %31s",
               start_time, end_time, &move_count, winner, reason) != 5) {
        return 0;
    }

    printf("\n===== MATCH END =====\n");
    if (strcmp(winner, "-") == 0) {   // server gửi "-" khi hòa
        printf("Result     : Draw\n");
    } else {
        printf("Result     : %s\n", strcmp(winner, my_username) == 0 ? "You win" : "You lose");
        printf("Winner     : %s\n", winner);
    }
    printf("Reason     : %s\n", reason);
    printf("Start time : %s\n", start_time);
    printf("End time   : %s\n", end_time);
    printf("Total moves: %d\n", move_count);

    players_left = 2;
    moves_left = move_count;
    my_turn = 0;
    return 1;
}
