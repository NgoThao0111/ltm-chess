#include <stdio.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#define PORT 8080
#define BUFFER 1024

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

int main(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd == -1) {
        perror("socket");
        return 1;
    }

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("connect");
        close(fd);
        return 1;
    }

    char buffer[BUFFER];
    int keyboard_open = 1;
    int exit_code = 0;

    while (1) {
        fd_set read_fds;
        FD_ZERO(&read_fds);
        FD_SET(fd, &read_fds);

        if (keyboard_open) {
            FD_SET(STDIN_FILENO, &read_fds);
        }

        int max_fd = fd > STDIN_FILENO ? fd : STDIN_FILENO;

        if (select(max_fd + 1, &read_fds, NULL, NULL, NULL) == -1) {
            if (errno == EINTR) continue;

            perror("select");
            exit_code = 1;
            break;
        }

        // Nhận và in dữ liệu bất cứ khi nào server gửi đến.
        if (FD_ISSET(fd, &read_fds)) {
            int received = recv(fd, buffer, sizeof(buffer), 0);

            if (received == 0) {
                puts("\nServer da dong ket noi.");
                break;
            }

            if (received < 0) {
                if (errno == EINTR) continue;

                perror("recv");
                exit_code = 1;
                break;
            }

            fwrite(buffer, 1, (size_t)received, stdout);
            fflush(stdout);
        }

        // Đọc lệnh từ bàn phím và gửi lên server.
        if (keyboard_open && FD_ISSET(STDIN_FILENO, &read_fds)) {
            int length = read(STDIN_FILENO, buffer, sizeof(buffer));

            if (length == 0) {
                // Hết đầu vào: ngừng gửi nhưng vẫn nhận phản hồi.
                keyboard_open = 0;
                shutdown(fd, SHUT_WR);
            } else if (length < 0) {
                if (errno == EINTR) continue;

                perror("read");
                exit_code = 1;
                break;
            } else if (send_all(fd, buffer, (size_t)length) == -1) {
                perror("send");
                exit_code = 1;
                break;
            }
        }
    }

    close(fd);
    return exit_code;
}
