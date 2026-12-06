#include <stdio.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <string.h>
#define MAX_PRODUCTS 32

int main(int argc, char* argv[]) {
    // if(argc != 3) {
    //     printf("Correct syntax: ./client <server_ip> <port>");
    //     return 1;
    // }
    int client_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    struct sockaddr_in addr;
    addr.sin_family = AF_INET;
    // addr.sin_addr.s_addr = inet_addr(argv[1]);
    // addr.sin_port = htons(atoi(argv[2]));
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(8080);

    if(connect(client_socket, (struct sockaddr*) &addr, sizeof(addr)) == -1) {
        perror("connect");
        close(client_socket);
        return 1;
    }

    char buffer[1024];
    char request[1024];
    int bytes_received = recv(client_socket, buffer, sizeof(buffer) - 1, 0);
    if(bytes_received == -1) {
        perror("recv");
        close(client_socket);
        return 1;
    }
    buffer[bytes_received] = '\0';
    printf(buffer);
    if(strncmp(buffer, "200 ", 4) != 0) {
        close(client_socket);
        return 1;
    }
    while(1) {
        memset(request, 0, sizeof(request));
        memset(buffer, 0, sizeof(buffer));
        printf("> ");
        fgets(request, sizeof(request), stdin);
        int bytes_sent = send(client_socket, request, strlen(request), 0);
        if(bytes_sent == -1) {
            perror("send");
            close(client_socket);
            return 1;
        }
        if(strncmp(request, "LIST ", 5) == 0) {
            while(1) {
                bytes_received = recv(client_socket, buffer, sizeof(buffer) - 1, 0);
                if(bytes_received <= 0) {
                    perror("recv");
                    close(client_socket);
                    return 1;
                }
                buffer[bytes_received] = '\0';
                printf(buffer);
                if(strncmp(buffer, "END", 3) == 0) break;
                memset(buffer, 0, sizeof(buffer));
            }
        }
        bytes_received = recv(client_socket, buffer, sizeof(buffer) - 1, 0);
        if(bytes_received <= 0) {
            perror("recv");
            close(client_socket);
            return 1;
        }
        buffer[bytes_received] = '\0';
        printf(buffer);
        if(strncmp(request, "QUIT", 4) == 0 && strncmp(buffer, "200 ", 4) == 0) break;
        continue;
    }
    close(client_socket);
    return 0;
}