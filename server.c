#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <errno.h>
#include <ctype.h> 
#include <time.h>
#include <arpa/inet.h>
#include <limits.h>

#define PORT 8080
#define MAX_CLIENTS 100
#define BUFFER 1024
#define USER_FILE "users.txt"   // file lưu tài khoản
#define NAME_LEN 32             // độ dài tối đa của username/password
#define BOARD_SIZE 10
#define MAX_MOVES (BOARD_SIZE * BOARD_SIZE)
#define MAX_MATCHES (MAX_CLIENTS / 2)
#define MATCH_LOG_FILE "matches.log"
#define MAX_INVITES MAX_CLIENTS  // mỗi người chỉ gửi 1 lời mời cùng 1 lúc
#define LOG_BUFFER (MAX_MOVES * (NAME_LEN + 32) + 512)

typedef enum SessionState {
    CONNECTED,
    FREE,
    INVITING,
    INGAME
} SessionState;

// tham khảo RULES.md để biết quy tắc dùng mutex đối với từng trường
typedef struct {
    int client_socket; 
    int array_index;
    SessionState state;
    char username[NAME_LEN]; 
    int score; 

} ClientSession;

typedef struct {
    int id;
    int sender_index; //người gửi
    int receiver_index;  //người nhận
} Invite;

Invite invites[MAX_INVITES];
int next_invite_id = 1;

typedef struct {
    char username[NAME_LEN];
    char password[NAME_LEN];
    int score;
} Account;

typedef struct {
    int row;
    int column;
} Move;

typedef struct {
    int active;
    int id;
    int players[2];              // Index trong clients[], X trước O
    int turn;                    // 0: X, 1: O
    char board[BOARD_SIZE][BOARD_SIZE];
    Move moves[MAX_MOVES];
    int move_count;
    time_t start_time;
    char ip_addresses[2][INET_ADDRSTRLEN];
} Match;

Match matches[MAX_MATCHES];
int next_match_id = 1;

ClientSession* clients[MAX_CLIENTS];
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void *handle_client(void *arg);
int handle_command(int index, const char *command);

void handle_register(int index, const char *command);
void handle_login(int index, const char *command);
void handle_logout(int index);
void handle_list(int index);
void handle_challenge(int index, const char *command);
void handle_accept(int index, const char *command);
void handle_deny(int index, const char *command);
void handle_cancel(int index);
void handle_move(int index, const char *command);
void handle_surrender(int index, const char *command);
int handle_quit(int index, const char *command);

int valid_username(const char *name); // kiểm tra username có hợp lệ không
int valid_password(const char *password); // kiểm tra password có hợp lệ không
int is_command(const char *command, const char *name);
void disconnect_client(int index);

// phải gọi khi mutex đang khóa

int find_account(const char *username, Account *result); // tìm account bằng username, gán account tìm được vào địa chỉ được truyền vào
int add_account(const Account *acc); // thêm account vào file users.txt
int get_rank(int score);
int is_online(const char *username);
int find_client_by_username(const char *username);  // trả về index, -1 nếu không có
Invite *find_invite(int id);   // NULL nếu không có
Invite *add_invite(int sender, int receiver);      // NULL nếu hết chỗ
int cancel_invites_to(int receiver, int sockets[], Invite cancelled_invites[]);
Match *create_match(int sender, int receiver);
Match *find_match(int index);
int has_five(const Match *match, int row, int column);
int save_scores(const Match *match, const int scores[2]);
void finish_match(Match *match, int winner, const char *reason);

// hạn chế gọi khi mutex đang khóa 
void handle_wrong_state(int client_socket, SessionState state, SessionState current_state);


// khi send_message cho client thuộc thread khác, chưa giải quyết vấn đề file descriptor của socket có thể bị gắn cho 1 client khác rồi
// gpt bảo là dùng dup cho socket đó nhưng cần sửa nhiều nên chưa thêm vào
#define SEND_OK 0
#define SEND_ERROR -1
// gửi message cho đến khi gặp '\0'
int send_message(int client_socket, const char *message) {
    size_t length = strlen(message);
    size_t total_sent = 0;

    // MSG_NOSIGNAL: nếu client đã ngắt kết nối, hàm send sẽ không gửi tín hiệu SIGPIPE tới server
    // Bình thường khi hàm send gặp lỗi, hệ điều hành có thể phát tín hiệu SIGPIPE -> có thể khiến toàn bộ tiến trình server bị kết thúc, không chỉ client
    // MSG_DONTWAIT: nếu gửi cho client có bộ đệm gửi đã đầy, hàm send sẽ ngay lập tức trả về lỗi EAGAIN thay vì block thread
    // Từ đó send_message nhận tín hiệu lỗi và shutdown client đó và thread lại tiếp tục chạy
    while (total_sent < length) {
        ssize_t sent = send(
            client_socket,
            message + total_sent,
            length - total_sent,
            MSG_NOSIGNAL | MSG_DONTWAIT
        );

        if (sent > 0) {
            total_sent += (size_t)sent;
        } else if (sent < 0 && errno == EINTR) {
            continue;
        } else {
            shutdown(client_socket, SHUT_RDWR);
            return SEND_ERROR;
        }
    }
    return SEND_OK;
}

/*
Ý nghĩa giá trị trả về
1: đọc thành công 1 lệnh
0: client ngắt kết nối
-1: hàm recv gặp lỗi
-2: lệnh quá dài vượt quá buffer
-3: lệnh chứa kí tự \0 ko hợp lệ
-4: lệnh rỗng
*/
#define READ_OK 1
#define READ_DISCONNECTED 0
#define READ_ERROR -1
#define READ_TOO_LONG -2
#define READ_INVALID_MESSAGE -3
// Nhận từng char message bằng cách gọi recv liên tục cho đến khi gặp '\n' nhưng nếu gặp '\0' trước thì báo lỗi
int read_message(int client_socket, char *message, int size) {
    if (message == NULL || size < 1) return READ_ERROR;
    int i = 0;
    int too_long = 0;
    int invalid = 0;
    while (1) {
        char c;
        int received = recv(client_socket, &c, 1, 0);
        if (received == 0) return READ_DISCONNECTED; // client đã ngắt kết nối
        if (received < 0) {
            if (errno == EINTR) continue; 
            return READ_ERROR;
        }
        if (c == '\n') {
            if(invalid) return READ_INVALID_MESSAGE;
            if(too_long) return READ_TOO_LONG;
            message[i] = '\0';
            return READ_OK;
        }

        if (invalid || too_long) continue; // nếu đã có flag vấn đề thì skip đến cuối

        if (c == '\0') {
            invalid = 1;
            continue;
        }

        if (i < size - 1) message[i++] = c;
        else too_long = 1;
    }
}

int main() {
    int server_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server_socket == -1) {
        perror("socket");
        return 1;
    }    

    // Sau khi ngắt server, thay vì ngắt kết nối luôn thì kết nối đang ở trong trạng thái TIME_WAIT nên sẽ không bind được
    // setsockopt cho SO_REUSEADDR cho phép tái sử dụng địa chỉ ip và cổng kể cả đang ở trong trạng thái TIME_WAIT 
    int reuse_addr = 1; // 1 là cho phép tái sử dụng
    if(setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &reuse_addr, sizeof(reuse_addr)) == -1) {
        perror("setsockopt");
        close(server_socket);
        return 1;
    }

    struct sockaddr_in server_addr = {0};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(PORT);
    server_addr.sin_addr.s_addr = INADDR_ANY;

    if(bind(server_socket, (struct sockaddr*)&server_addr, sizeof(server_addr)) == -1) {
        perror("bind");
        close(server_socket);
        return 1;
    }

    if(listen(server_socket, MAX_CLIENTS) == -1) {
        perror("listen");
        close(server_socket);
        return 1;
    }

    printf("Caro server listening on port %d.\n", PORT);
    fflush(stdout); // nội dung printf có thể vẫn được giữ tại stdout, dùng fflush để đẩy nội dung ra terminal

    for(int i = 0; i < MAX_CLIENTS; i++) {
        clients[i] = NULL;
    }

    while (1) {
        int client_socket = accept(server_socket, NULL, NULL);
        if (client_socket == -1) {
            if (errno == EINTR) {
                // EINIR là lỗi 1 hàm blocking bị gián đoạn bởi signal, nên không cần kết thúc luôn chương trình
                continue;
            }
            if (errno == ECONNABORTED) {
                // ECONNABORTED là lỗi khi kết nối mạng đã thiết lập bị ngắt đột ngột do lỗi phần mềm ở phía máy local hoặc do tầng giao thức mạng nội bộ, chứ không phải do lỗi máy chủ
                // Có thể xảy ra khi client hủy kết nối trước khi accept() hoàn thành.
                continue;
            }
            perror("accept");
            break;
        }
        pthread_mutex_lock(&lock);
        // Quản lý danh sách các client kết nối tới server bằng mảng, client mới sẽ được thêm vào ô trống (-1) đầu tiên của mảng
        int index = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i] == NULL) {
                index = i;
                break;
            }
        }
        // Nếu index = -1 nghĩa là mảng clients đã đầy, không còn chỗ trống cho client mới
        if (index == -1) {
            pthread_mutex_unlock(&lock);
            char *message = "309 SERVER_FULL\n";
            // MSG_DONTWAIT: hàm send sẽ không chặn server, server vẫn tiếp tục chạy bình thường
            send(client_socket, message, strlen(message), MSG_DONTWAIT | MSG_NOSIGNAL);
            close(client_socket);
            continue;
        }
        ClientSession *session = malloc(sizeof(ClientSession));
        if(session == NULL) {
            // malloc failed
            pthread_mutex_unlock(&lock);
            // stderr là luồng xuất lỗi, dùng để in ra các thông báo lỗi, vẫn hiển thị trên terminal nhưng có thể lưu riêng các log gồm các thông báo lỗi ra 1 file riêng
            fprintf(stderr, "malloc failed: %s\n", strerror(errno));
            char *message = "309 SERVER_FULL\n";
            send(client_socket, message, strlen(message), MSG_DONTWAIT | MSG_NOSIGNAL);
            close(client_socket);
            continue;
        }
        session->client_socket = client_socket;
        session->array_index = index;
        session->state = CONNECTED;
        session->username[0] = '\0';

        clients[index] = session;

        pthread_t thread;
        int result = pthread_create(&thread, NULL, handle_client, session);
        if (result != 0) {
            clients[index] = NULL;
            // can't create thread
            pthread_mutex_unlock(&lock);
            free(session);
            fprintf(stderr, "pthread_create: %s\n", strerror(result));
            char *message = "309 SERVER_FULL\n";
            send(client_socket, message, strlen(message), MSG_DONTWAIT | MSG_NOSIGNAL);
            close(client_socket);
            continue;
        }
        printf("New client connected!\n");
        fflush(stdout);
        pthread_mutex_unlock(&lock);
        // pthread_detach() giúp hệ thống tự động giải phóng tài nguyên của thread đó ngay khi nó kết thúc, mà không cần thread khác gọi pthread_join()
        pthread_detach(thread);
    }
    // thiếu cơ chế xử lý ở các client đang kết nối khi server dừng lại do lỗi
    // dừng do ctrl+C thì chịu :)) chắc là sẽ xử lý ở client
    close(server_socket);
    return 1;
}

void *handle_client(void *arg) {
    ClientSession *session = (ClientSession *)arg;
    char command[BUFFER];

    while (1) {
        int result = read_message( session->client_socket, command, sizeof(command));

        if (result == READ_OK) {
            printf("Client %d sent: %s\n", session->client_socket, command);
            fflush(stdout);

            if (!handle_command(session->array_index, command)) {
                break;
            }
        } 
        else if (result == READ_TOO_LONG) {
            if (send_message(session->client_socket,"227 MESSAGE_TOO_LONG\n" ) == SEND_ERROR) {
                break;
            }
        } 
        else if (result == READ_INVALID_MESSAGE) {
            if (send_message( session->client_socket, "203 SYNTAX_ERROR\n") == SEND_ERROR) {
                break;
            }
        } 
        else {
            break;
        }
    }

    disconnect_client(session->array_index);
    return NULL;
}

int handle_command(int index, const char *command) {
    int socket = clients[index]->client_socket;
    int expected_arguments;

    // Xác định lệnh và số tham số cần có.
    if (is_command(command, "REGISTER") ||
        is_command(command, "LOGIN") ||
        is_command(command, "MOVE")) {
        expected_arguments = 2;
    } else if (is_command(command, "CHALLENGE") ||
               is_command(command, "ACCEPT") ||
               is_command(command, "DENY")) {
        expected_arguments = 1;
    } else if (is_command(command, "LOGOUT") ||
               is_command(command, "LIST") ||
               is_command(command, "CANCEL") ||
               is_command(command, "SURRENDER") ||
               is_command(command, "QUIT")) {
        expected_arguments = 0;
    } else {
        send_message(socket, "204 UNKNOWN_COMMAND\n");
        return 1;
    }

    // %*s bỏ qua tên lệnh; extra phát hiện tham số thứ ba.
    char arg1[BUFFER], arg2[BUFFER], extra;
    int count = sscanf(command, "%*s %1023s %1023s %c",
                       arg1, arg2, &extra);

    if (count < 0) count = 0;

    if (count != expected_arguments) {
        send_message(socket, "203 SYNTAX_ERROR\n");
        return 1;
    }

    // ID phải là số nguyên đầy đủ, không nhận kiểu "1abc".
    if (is_command(command, "ACCEPT") ||
        is_command(command, "DENY")) {
        char *end;
        errno = 0;
        long id = strtol(arg1, &end, 10);

        if (arg1 == end || *end != '\0' || errno == ERANGE ||
            id < INT_MIN || id > INT_MAX) {
            send_message(socket, "203 SYNTAX_ERROR\n");
            return 1;
        }
    }

    // Cú pháp hợp lệ mới gọi hàm xử lý.
    if (is_command(command, "REGISTER")) {
        handle_register(index, command);
    } else if (is_command(command, "LOGIN")) {
        handle_login(index, command);
    } else if (is_command(command, "LOGOUT")) {
        handle_logout(index);
    } else if (is_command(command, "LIST")) {
        handle_list(index);
    } else if (is_command(command, "CHALLENGE")) {
        handle_challenge(index, command);
    } else if (is_command(command, "CANCEL")) {
        handle_cancel(index);
    } else if (is_command(command, "DENY")) {
        handle_deny(index, command);
    } else if (is_command(command, "ACCEPT")) {
        handle_accept(index, command);
    } else if (is_command(command, "MOVE")) {
        handle_move(index, command);
    } else if (is_command(command, "SURRENDER")) {
        handle_surrender(index, command);
    } else if (is_command(command, "QUIT")) {
        return handle_quit(index, command);
    }

    return 1;
}

void handle_wrong_state(int client_socket, SessionState state, SessionState current_state) {
    // Dùng current_state thay vì lấy giá trị trực tiếp từ mảng
    // Vì ko dùng mutex nên có thể giá trị thật của client đã bị thay đổi khi gọi hàm
    if(current_state == state) {
        return;
    }
    if(state == CONNECTED) {
        send_message(client_socket, "206 ALREADY_LOGGED_IN\n");
        return;
    }
    if(state == FREE) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT_AUTHENTICATED\n");
            return;
        }
        if(current_state == INVITING) {
            send_message(client_socket, "214 ALREADY_INVITING\n");
            return;
        }
        if(current_state == INGAME) {
            send_message(client_socket, "210 ALREADY_IN_GAME\n");
            return;
        }
    }
    if(state == INVITING) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT_AUTHENTICATED\n");
            return;
        }
        if(current_state == FREE) {
            send_message(client_socket, "218 NOT_INVITING\n");
            return;
        }
        if(current_state == INGAME) {
            send_message(client_socket, "210 ALREADY_IN_GAME\n");
            return;
        }
    }
    if(state == INGAME) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT_AUTHENTICATED\n");
            return;
        }
        if(current_state == FREE) {
            send_message(client_socket, "219 NOT_INGAME\n");
            return;
        }
        if(current_state == INVITING) {
            send_message(client_socket, "219 NOT_INGAME\n");
            return;
        }
    }
    return;
}

// REGISTER <username> <password>
void handle_register(int index, const char *command) {
    // không cần dùng mutex cho client_socket vì chỉ thread này mới thay đổi đc client_socket
    int client_socket = clients[index]->client_socket;
    pthread_mutex_lock(&lock);
    int current_state = clients[index]->state;
    pthread_mutex_unlock(&lock);
    if (current_state != CONNECTED) {
        handle_wrong_state(client_socket, CONNECTED, current_state);
        return;
    }
    Account acc;
    if (sscanf(command, "REGISTER %31s %31s", acc.username, acc.password) != 2) {
        send_message(client_socket, "203 SYNTAX_ERROR\n");
        return;
    }
    if (!valid_username(acc.username)) {
        send_message(client_socket, "201 INVALID_USERNAME\n");
        return;
    }
    if (!valid_password(acc.password)) {
        send_message(client_socket, "202 INVALID_PASSWORD\n");
        return;
    }
    acc.score = 0;  // mặc định 0 điểm

    const char *reply;
    pthread_mutex_lock(&lock);
    if (find_account(acc.username, NULL)) {
        reply = "200 USERNAME_IN_USE\n";
    } else if (add_account(&acc) == -1) {
        reply = "999 UNKNOWN_ERROR\n";
    } else {
        reply = "101 REGISTER_SUCCESS\n";
        printf("New account: %s\n", acc.username);
        fflush(stdout);
    }
    pthread_mutex_unlock(&lock);
    send_message(client_socket, reply);  // gửi sau khi mở khóa
}

int valid_username(const char *name){
    int len = strlen(name);
    if(len == 0 || len > 30) {
        return 0;
    }
    for(int i = 0; i < len; i++) {
        if(!isalnum(name[i])) {  //chữ cái hoặc chữ số
            return 0;
        }
    }
    return 1;
}

int valid_password(const char *password) {
    int len = strlen(password);
    return len >= 1 && len <= 30;
}

int find_account(const char *username, Account *result) {
    FILE *f = fopen(USER_FILE, "r");
    if(f == NULL) {
        return 0;   // chưa có file
    }
    Account acc;
    while (fscanf(f, "%31s %31s %d", acc.username, acc.password, &acc.score) == 3) {
        if(strcmp(acc.username, username) == 0) {
            if(result != NULL) *result = acc;
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

int add_account(const Account *acc) {
    FILE *f = fopen(USER_FILE, "a");  // ghi vào cuối file
    if(f == NULL) {
        return -1;
    }
    fprintf(f, "%s %s %d\n", acc->username, acc->password, acc->score);
    fclose(f);
    return 0;
}

// LOGIN <username> <password>
void handle_login(int index, const char *command) {
    pthread_mutex_lock(&lock);
    int current_state = clients[index]->state;
    pthread_mutex_unlock(&lock);
    if (current_state != CONNECTED) {
        handle_wrong_state(clients[index]->client_socket, CONNECTED, current_state);
        return;
    }
    char username[NAME_LEN], password[NAME_LEN];
    if(sscanf(command, "LOGIN %31s %31s", username, password) != 2) {
        send_message(clients[index]->client_socket, "203 SYNTAX_ERROR\n");
        return;
    }
    char reply[64];
    Account acc;
    pthread_mutex_lock(&lock);
    if (!find_account(username, &acc) || strcmp(acc.password, password) != 0) {
        pthread_mutex_unlock(&lock);
        send_message(clients[index]->client_socket, "205 WRONG_USERNAME_OR_PASSWORD\n");
    } 
    else if (is_online(username)) {
        pthread_mutex_unlock(&lock);
        send_message(clients[index]->client_socket, "207 ACCOUNT_IN_USE\n");
    } 
    else {
        strcpy(clients[index]->username, username);
        int rank = get_rank(acc.score);
        clients[index]->state = FREE;
        clients[index]->score = acc.score;
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof(reply), "102 LOGIN_SUCCESS %d %d\n", acc.score, rank);
        send_message(clients[index]->client_socket, reply);
        printf("User %s logged in\n", username);
        fflush(stdout);
    }
}

int is_online(const char *username) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i] != NULL && strcmp(clients[i]->username, username) == 0) {
            return 1;
        }
    }
    return 0;
}

// hạng = 1 + lượng người có điểm coa hơn mình
int get_rank(int score) {
    FILE *f = fopen(USER_FILE, "r");
    if (f == NULL) return 1;

    Account acc;
    int count = 0;             // đếm số người có điểm cao hơn bản thân
    while (fscanf(f, "%31s %31s %d", acc.username, acc.password, &acc.score) == 3) {
        if (acc.score > score) {
            count++;
        }
    }
    fclose(f);
    return count + 1;
}

// LOGOUT
void handle_logout(int index) {
    int my_socket = clients[index]->client_socket;
    int cancelled[MAX_INVITES];
    char username[NAME_LEN];
    Invite cancelled_invites[MAX_INVITES];

    pthread_mutex_lock(&lock);

    int state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }

    // Hủy lời mời gửi, đưa người gửi về FREE.
    int n_cancelled = cancel_invites_to(index, cancelled, cancelled_invites);
    char reply[64];
    strcpy(username, clients[index]->username);

    clients[index]->state = CONNECTED;
    clients[index]->username[0] = '\0';
    clients[index]->score = -1;

    send_message(my_socket, "103 LOGOUT_SUCCESS\n");
        for (int i = 0; i < n_cancelled; i++) {
        snprintf(reply, sizeof(reply), "302 INVITE_CANCELLED %d\n", cancelled_invites[i].id);
        send_message(cancelled[i], reply);
    }
    pthread_mutex_unlock(&lock);

    printf("User %s logged out\n", username);
    fflush(stdout);
}

// LIST
void handle_list(int index) {
    pthread_mutex_lock(&lock);
    int current_state = clients[index]->state;
    pthread_mutex_unlock(&lock);
    if (current_state != FREE) {
        handle_wrong_state(clients[index]->client_socket, FREE, current_state);
        return;
    }
    char reply[MAX_CLIENTS][64];
    int count = 0;
    pthread_mutex_lock(&lock);
    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(i != index && clients[i] != NULL && clients[i]->state == FREE) {
            if(abs(get_rank(clients[index]->score) - get_rank(clients[i]->score)) <= 10) {
                count++;
                snprintf(reply[count], sizeof(reply[count]), "%s %d %d\n", clients[i]->username, get_rank(clients[i]->score), clients[i]->score);
            }
        }
    }
    snprintf(reply[0], sizeof(reply[0]), "104 LIST_SUCCESS %d\n", count);
    pthread_mutex_unlock(&lock);
    for(int i = 0; i <= count; i++) {
        send_message(clients[index]->client_socket, reply[i]);
    }
}

int find_client_by_username(const char *username) {
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i] != NULL && strcmp(clients[i]->username, username) == 0) {
            return i;
        }
    }
    return -1;
}

// CHALLENGE <username>
void handle_challenge(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    char target_name[NAME_LEN];
    if (sscanf(command, "CHALLENGE %31s", target_name) != 1) {
        send_message(my_socket, "203 SYNTAX_ERROR\n");
        return;
    }

    char ok[64], msg[BUFFER], my_name[NAME_LEN];
    const char *reply;
    int cancelled[MAX_INVITES], n_cancelled = 0;
    Invite cancelled_invites[MAX_INVITES];
    int target_socket = -1, invite_id = 0;

    pthread_mutex_lock(&lock);
    int state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }
    strcpy(my_name, clients[index]->username);
    int target_index = find_client_by_username(target_name);

    if (strcmp(target_name, my_name) == 0) {
        reply = "208 SELF_CHALLENGE\n";
    } else if (target_index == -1) {
        // không online: có tài khoản thì 211, không có thì 212
        reply = find_account(target_name, NULL) ? "211 PLAYER_OFFLINE\n" : "212 UNKNOWN_USERNAME\n";
    } else if (clients[target_index]->state != FREE) {
        reply = "215 PLAYER_NOT_FREE\n";
    } else if (abs(get_rank(clients[index]->score) - get_rank(clients[target_index]->score)) > 10) {
        reply = "213 RANK_INVALID\n";
    } else {
        Invite *c = add_invite(index, target_index);
        if (c == NULL) {
            reply = "217 SERVER_INVITE_FULL\n";
        } else {
            clients[index]->state = INVITING;
            invite_id = c->id;
            target_socket = clients[target_index]->client_socket;
            //gửi lời mời thì hủy mọi lời mời đang gửi tới mình
            n_cancelled = cancel_invites_to(index, cancelled, cancelled_invites);
            snprintf(ok, sizeof(ok), "105 CHALLENGE_SENT %d\n", invite_id);
            reply = ok;
        }
    }

    send_message(my_socket, reply);
    if (target_socket != -1) {
        snprintf(msg, sizeof(msg), "301 NEW_INVITE %d %s\n", invite_id, my_name);
        send_message(target_socket, msg);
    }
    for (int i = 0; i < n_cancelled; i++) {
        snprintf(msg, sizeof(msg), "302 INVITE_CANCELLED %d\n", cancelled_invites[i].id);
        send_message(cancelled[i], msg);
    }
    pthread_mutex_unlock(&lock);
}

// CANCEL <challenge_id>
void handle_cancel(int index) {
    int my_socket = clients[index]->client_socket;

    const char *reply;
    char cancel_message[64];
    int receiver_socket = -1;

    pthread_mutex_lock(&lock);
    int state = clients[index]->state;
    if (state != INVITING) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, INVITING, state);
        return;
    }
    Invite tmp;
    tmp.id = 0;
    for (int i = 0; i < MAX_INVITES; i++) {
        if (invites[i].id != 0 && invites[i].sender_index == index) {
            tmp = invites[i];
            receiver_socket = clients[invites[i].receiver_index]->client_socket;
            invites[i].id = 0;
            break; // vì mỗi người chỉ được phép gửi 1 lời mời cùng 1 lúc
        }
    }
    if (tmp.id == 0) {
        reply = "222 CANNOT_CANCEL\n";
    } else {
        clients[index]->state = FREE;
        reply = "108 CANCEL_SUCCESS\n";
    }

    send_message(my_socket, reply);
    if (receiver_socket != -1 && tmp.id != 0) {
        snprintf(cancel_message, sizeof(cancel_message), "302 INVITE_CANCELLED %d\n", tmp.id);
        send_message(receiver_socket, cancel_message);
    }
    pthread_mutex_unlock(&lock);
}

// DENY <challenge_id>
void handle_deny(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    int id;

    if (sscanf(command, "DENY %d", &id) != 1) {
        send_message(my_socket, "203 SYNTAX_ERROR\n");
        return;
    }

    const char *reply;
    int sender_socket = -1;

    pthread_mutex_lock(&lock);

    int state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }

    Invite *c = find_invite(id);

    if (c == NULL) {
        reply = "216 UNKNOWN_INVITE\n";
    } else if (c->receiver_index != index) {
        reply = "223 NOT_INVITE_RECEIVER\n";
    } else {
        ClientSession *sender = clients[c->sender_index];

        if (sender != NULL) {
            sender->state = FREE;
            sender_socket = sender->client_socket;
        }

        c->id = 0;
        reply = "107 DENY_SUCCESS\n";
    }

    send_message(my_socket, reply);

    if (sender_socket != -1) {
        send_message(sender_socket, "303 INVITE_DENIED\n");
    }

    pthread_mutex_unlock(&lock);
}

// ACCEPT <invite_id>
void handle_accept(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    int id;
    char extra;

    if (sscanf(command, "ACCEPT %d %c", &id, &extra) != 1) {
        send_message(my_socket, "203 SYNTAX_ERROR\n");
        return;
    }

    pthread_mutex_lock(&lock);

    SessionState state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }

    Invite *c = find_invite(id);
    const char *error = NULL;

    if (c == NULL) {
        error = "216 UNKNOWN_INVITE\n";
    } else if (c->receiver_index != index) {
        error = "223 NOT_INVITE_RECEIVER\n";
    } else if (clients[c->sender_index] == NULL || clients[c->sender_index]->state != INVITING) {
        c->id = 0;
        error = "216 UNKNOWN_INVITE\n";
    }

    if (error != NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, error);
        return;
    }

    int sender = c->sender_index;
    Match *match = create_match(sender, index);

    if (match == NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, "999 UNKNOWN_ERROR\n");
        return;
    }

    c->id = 0;

    int cancelled[2 * MAX_INVITES];
    Invite cancelled_invites[2 * MAX_INVITES];
    int count = cancel_invites_to(index, cancelled, cancelled_invites);
    count += cancel_invites_to(sender, cancelled + count, cancelled_invites + count);

    clients[sender]->state = INGAME;
    clients[index]->state = INGAME;

    send_message(my_socket, "106 ACCEPT_SUCCESS\n");
    send_message(clients[sender]->client_socket, "304 INVITE_ACCEPTED\n");

    char message[128];

    // username1 cầm X và đi trước; username2 cầm O.
    snprintf(message, sizeof(message), "305 NEW_MATCH %d %s %s\n", match->id, clients[sender]->username, clients[index]->username);
    send_message(clients[sender]->client_socket, message);
    send_message(my_socket, message);

    for (int i = 0; i < count; i++) {
        snprintf(message, sizeof(message), "302 INVITE_CANCELLED %d\n", cancelled_invites[i].id);
        send_message(cancelled[i], message);
    }

    pthread_mutex_unlock(&lock);
}

Invite *find_invite(int id) {
    if (id <= 0) return NULL;  // id = 0 là ô trống, không được khớp
    for (int i = 0; i < MAX_INVITES; i++) {
        if (invites[i].id == id) {
            return &invites[i];
        }
    }
    return NULL;
}

Invite *add_invite(int sender, int receiver) {
    for (int i = 0; i < MAX_INVITES; i++) {
        if (invites[i].id == 0) {
            invites[i].id = next_invite_id++;
            invites[i].sender_index = sender;
            invites[i].receiver_index = receiver;
            return &invites[i];
        }
    }
    return NULL;
}

// Ghi socket và invite của những người gửi bị hủy vào sockets[] và cancelled_invites[], trả về số lượng.
// Gửi thông báo cho họ SAU KHI mở khóa.
int cancel_invites_to(int receiver, int sockets[], Invite cancelled_invites[]) {
    int n = 0;
    for (int i = 0; i < MAX_INVITES; i++) {
        if (invites[i].id != 0 && invites[i].receiver_index == receiver) {
            ClientSession *s = clients[invites[i].sender_index];
            if (s != NULL) {
                s->state = FREE;
                sockets[n] = s->client_socket;
                cancelled_invites[n++] = invites[i];
            }
            invites[i].id = 0;
        }
    }
    return n;
}

Match *create_match(int sender, int receiver) {
    for (int i = 0; i < MAX_MATCHES; i++) {
        if (matches[i].active) continue;

        Match *match = &matches[i];
        memset(match, 0, sizeof(*match));

        match->players[0] = sender;
        match->players[1] = receiver;

        for (int p = 0; p < 2; p++) {
            struct sockaddr_in address;
            socklen_t length = sizeof(address);
            int socket = clients[match->players[p]]->client_socket;

            if (getpeername(socket, (struct sockaddr *)&address, &length) == -1 || inet_ntop(AF_INET, &address.sin_addr, match->ip_addresses[p], INET_ADDRSTRLEN) == NULL) {
                return NULL;
            }
        }

        match->start_time = time(NULL);
        if (match->start_time == (time_t)-1) return NULL;

        match->id = next_match_id++;
        match->active = 1;

        return match;
    }

    return NULL;
}

Match *find_match(int index) {
    for (int i = 0; i < MAX_MATCHES; i++) {
        if (matches[i].active && (matches[i].players[0] == index || matches[i].players[1] == index)) {
            return &matches[i];
        }
    }
    return NULL;
}

// Kiểm tra đúng tên lệnh
int is_command(const char *command, const char *name) {
    size_t length = strlen(name);

    return strncmp(command, name, length) == 0 && (command[length] == '\0' || isspace((unsigned char)command[length]));
}

// Nhận đúng hai số nguyên, có khoảng trắng ngăn cách
int parse_move(const char *command, long *row, long *column) {
    const char *p = command + 4;
    long values[2];

    for (int i = 0; i < 2; i++) {
        if (!isspace((unsigned char)*p)) return 0;

        while (isspace((unsigned char)*p)) p++;

        char *end;
        values[i] = strtol(p, &end, 10);

        if (end == p) return 0;
        p = end;
    }

    while (isspace((unsigned char)*p)) p++;
    if (*p != '\0') return 0;

    *row = values[0];
    *column = values[1];
    return 1;
}

void handle_move(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    long row, column;

    if (!parse_move(command, &row, &column)) {
        send_message(my_socket, "203 SYNTAX_ERROR\n");
        return;
    }

    pthread_mutex_lock(&lock);

    SessionState state = clients[index]->state;
    if (state != INGAME) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, INGAME, state);
        return;
    }

    Match *match = find_match(index);
    const char *error = NULL;

    if (match == NULL) {
        error = "999 UNKNOWN_ERROR\n";
    } else if (match->players[match->turn] != index) {
        error = "220 NOT_IN_TURN\n";
    } else if (row < 0 || row >= BOARD_SIZE || column < 0 || column >= BOARD_SIZE || match->board[row][column] != '\0') {
        error = "221 INVALID_MOVE\n";
    }

    if (error != NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, error);
        return;
    }

    int player = match->turn;

    match->board[row][column] = player == 0 ? 'X' : 'O';
    match->moves[match->move_count++] = (Move){(int)row, (int)column};

    send_message(my_socket, "109 MOVE_SUCCESS\n");

    char message[64];
    snprintf(message, sizeof(message), "307 OPPONENT_MOVED %ld %ld\n", row, column);

    int opponent = match->players[1 - player];
    send_message(clients[opponent]->client_socket, message);

    if (has_five(match, (int)row, (int)column)) {
        finish_match(match, player, "FIVE");
    }
    else if (match->move_count == MAX_MOVES) {
        finish_match(match, -1, "DRAW");
    }
    else {
        match->turn = 1 - player;
    }

    pthread_mutex_unlock(&lock);
}

int has_five(const Match *match, int row, int column) {
    const int directions[4][2] = { {0, 1}, {1, 0}, {1, 1}, {1, -1} };
    char symbol = match->board[row][column];

    for (int d = 0; d < 4; d++) {
        int count = 1;

        for (int sign = -1; sign <= 1; sign += 2) {
            int r = row + sign * directions[d][0];
            int c = column + sign * directions[d][1];

            while (r >= 0 && r < BOARD_SIZE && c >= 0 && c < BOARD_SIZE && match->board[r][c] == symbol) {
                count++;
                r += sign * directions[d][0];
                c += sign * directions[d][1];
            }
        }

        if (count >= 5) return 1;
    }

    return 0;
}

// Ghi điểm của cả hai người vào file tạm rồi đổi tên.
// Chỉ gọi khi đang giữ lock để tránh ghi đè giữa các trận.
int save_scores(const Match *match, const int scores[2]) {
    FILE *input = fopen(USER_FILE, "r");
    if (input == NULL) return -1;

    FILE *output = fopen(USER_FILE ".tmp", "w");
    if (output == NULL) {
        fclose(input);
        return -1;
    }

    int found[2] = {0, 0};
    int failed = 0;
    int fields;
    Account account;

    while ((fields = fscanf(input, "%31s %31s %d", account.username, account.password, &account.score)) == 3) {
        for (int i = 0; i < 2; i++) {
            if (strcmp(account.username, clients[match->players[i]]->username) == 0) {
                account.score = scores[i];
                found[i] = 1;
            }
        }

        if (fprintf(output, "%s %s %d\n", account.username, account.password, account.score) < 0) {
            failed = 1;
            break;
        }
    }

    if (fields != EOF || ferror(input) || !found[0] || !found[1]) {
        failed = 1;
    }

    if (fclose(input) != 0) failed = 1;
    if (fclose(output) != 0) failed = 1;

    if (failed || rename(USER_FILE ".tmp", USER_FILE) != 0) {
        remove(USER_FILE ".tmp");
        return -1;
    }

    return 0;
}

void format_time(time_t value, char *buffer, size_t size) {
    struct tm local_time;
    value += 7 * 3600;
    if (gmtime_r(&value, &local_time) == NULL || strftime(buffer, size, "%Y/%m/%d-%I:%M:%S%p", &local_time) == 0) {
        snprintf(buffer, size, "-");
    }
}

// winner là vị trí 0/1 trong players[], -1 là hòa.
// Phải gọi khi đang giữ lock.
void finish_match(Match *match, int winner, const char *reason) {
    if (!match->active) return;

    ClientSession *players[2] = {
        clients[match->players[0]],
        clients[match->players[1]]
    };

    int scores[2] = {
        players[0]->score,
        players[1]->score
    };

    if (winner != -1) {
        scores[winner] += 3;
        scores[1 - winner] = scores[1 - winner] - 3 > 0 ? scores[1 - winner] - 3 : 0;
    }

    int score_error = save_scores(match, scores) != 0;

    if (!score_error) {
        players[0]->score = scores[0];
        players[1]->score = scores[1];
    } else {
        fprintf(stderr, "Cannot save scores for match %d\n", match->id);
    }

    time_t end_time = time(NULL);
    if (end_time == (time_t)-1) {
        end_time = match->start_time;
    }
    char start_text[32];
    char end_text[32];

    format_time(match->start_time, start_text, sizeof(start_text));
    format_time(end_time, end_text, sizeof(end_text));

    const char *winner_name =
        winner == -1 ? "-" : players[winner]->username;

    char log[LOG_BUFFER];
    int length = snprintf(
        log, sizeof(log),
        "308 MATCH_END %s %s %d %s %s\n"
        "%s %s %d\n"
        "%s %s %d\n",
        start_text,
        end_text,
        match->move_count,
        winner_name,
        reason,
        players[0]->username,
        match->ip_addresses[0],
        players[0]->score,
        players[1]->username,
        match->ip_addresses[1],
        players[1]->score
    );

    for (int i = 0; i < match->move_count; i++) {
        length += snprintf(
            log + length,
            sizeof(log) - (size_t)length,
            "%d %s %d %d\n",
            i + 1,
            players[i % 2]->username,
            match->moves[i].row,
            match->moves[i].column
        );
    }

    int log_error = 0;
    FILE *file = fopen(MATCH_LOG_FILE, "a");

    if (file == NULL) {
        log_error = 1;
    } else {
        if (fputs(log, file) == EOF) log_error = 1;
        if (fclose(file) != 0) log_error = 1;
    }

    if (log_error) {
        fprintf(stderr, "Cannot save log for match %d\n", match->id);
    }

    for (int i = 0; i < 2; i++) {
        if (score_error || log_error) {
            send_message(players[i]->client_socket, "999 UNKNOWN_ERROR\n");
        }

        send_message(players[i]->client_socket, log);
    }

    players[0]->state = FREE;
    players[1]->state = FREE;
    match->active = 0;
}

void handle_surrender(int index, const char *command) {
    int my_socket = clients[index]->client_socket;

    const char *p = command + strlen("SURRENDER");
    while (isspace((unsigned char)*p)) p++;

    if (*p != '\0') {
        send_message(my_socket, "203 SYNTAX_ERROR\n");
        return;
    }

    pthread_mutex_lock(&lock);

    SessionState state = clients[index]->state;
    if (state != INGAME) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, INGAME, state);
        return;
    }

    Match *match = find_match(index);
    if (match == NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, "999 UNKNOWN_ERROR\n");
        return;
    }

    int loser = match->players[0] == index ? 0 : 1;

    send_message(my_socket, "110 SURRENDER_SUCCESS\n");
    finish_match(match, 1 - loser, "SURRENDER");

    pthread_mutex_unlock(&lock);
}

void disconnect_client(int index) {
    pthread_mutex_lock(&lock);

    ClientSession *session = clients[index];
    Match *match = find_match(index);

    if (match != NULL) {
        int loser = match->players[0] == index ? 0 : 1;
        finish_match(match, 1 - loser, "DISCONNECT");
    }

    // Hủy cả lời mời gửi đi và lời mời nhận được.
    for (int i = 0; i < MAX_INVITES; i++) {
        Invite *invite = &invites[i];

        if (invite->id == 0 || (invite->sender_index != index && invite->receiver_index != index)) {
            continue;
        }

        int other = invite->sender_index == index ? invite->receiver_index : invite->sender_index;

        if (clients[other] != NULL) {
            if (invite->receiver_index == index && clients[other]->state == INVITING) {
                clients[other]->state = FREE;
            }

            char message[64];
            snprintf(message, sizeof(message), "302 INVITE_CANCELLED %d\n", invite->id);

            send_message(clients[other]->client_socket, message);
        }

        invite->id = 0;
    }

    // Kết thúc gửi và bỏ phần dữ liệu client đã gửi sẵn.
    shutdown(session->client_socket, SHUT_WR);

    char ignored[BUFFER];
    for (int i = 0; i < 16; i++) {
        if (recv(session->client_socket, ignored, sizeof(ignored), MSG_DONTWAIT) <= 0) {
            break;
        }
    }

    close(session->client_socket);
    clients[index] = NULL;

    pthread_mutex_unlock(&lock);
    printf("Client disconnected!\n");
    fflush(stdout);
    free(session);
}

// Cùng quy ước với handle_command: 1 tiếp tục đọc, 0 thoát.
int handle_quit(int index, const char *command) {
    int socket = clients[index]->client_socket;

    const char *p = command + strlen("QUIT");
    while (isspace((unsigned char)*p)) p++;

    if (*p != '\0') {
        send_message(socket, "203 SYNTAX_ERROR\n");
        return 1;
    }

    send_message(socket, "111 QUIT_SUCCESS\n");
    return 0;
}
