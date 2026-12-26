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

typedef enum {
    CONNECTED,
    FREE,
    INVITING,
    INGAME
} ClientState;

int send_all(int fd, const char *data, size_t length);

int is_help_command(const char *input, int length);

void print_help(void);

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
                printf("\nCannot connect to Server");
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
            fwrite(buffer, 1, (size_t)received, stdout);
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
            int length = read(STDIN_FILENO, buffer, sizeof(buffer));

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
            else if (send_all(client_socket, buffer, (size_t)length) == -1) {
                perror("send");
                close(client_socket);
                return 1;
            }
            else waiting_response = 1;
        }
    }

    close(client_socket);
    return 0;
}

int send_all(int fd, const char *data, size_t length) {
    while (length > 0) {
        int sent = send(fd, data, length, MSG_NOSIGNAL);

        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return -1;

        data += sent;
        length -= (size_t)sent;
    }
    return 0;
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
        "  MOVE <row> <column>              Make a move at (row, column), coordinates 0-14\n"
        "  SURRENDER                        Surrender the game\n"
        "Available at all times:\n"
        "  QUIT                             Exit the application\n"
        "  /help                            Display this help message\n"
    );
}
