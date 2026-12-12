#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <errno.h>
#include <ctype.h> 

#define PORT 8080
#define MAX_CLIENTS 100
#define BUFFER 1024
#define USER_FILE "users.txt"   // file lưu tài khoản
#define NAME_LEN 32             // độ dài tối đa của username/password
#define BOARD_SIZE 15
#define MAX_MOVES (BOARD_SIZE * BOARD_SIZE)
#define MAX_MATCHES (MAX_CLIENTS / 2)
#define MATCH_LOG_FILE "matches.log"
#define LOG_BUFFER 8192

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

#define MAX_CHALLENGES MAX_CLIENTS  // mỗi người chỉ gửi 1 lời mời lúc một

typedef struct {
    int id;
    int sender; //người gửi
    int receiver;  //người nhận
} Challenge;

Challenge challenges[MAX_CHALLENGES];
int next_challenge_id = 1;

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
} Match;

Match matches[MAX_MATCHES];
int next_match_id = 1;

ClientSession* clients[MAX_CLIENTS];
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void *handle_client(void *arg);
void handle_command(int index, const char *command);

void handle_register(int index, const char *command);
void handle_login(int index, const char *command);
void handle_logout(int index);
void handle_list(int index);
void handle_challenge(int index, const char *command);
void handle_accept(int index, const char *command);
void handle_deny(int index, const char *command);
void handle_cancel(int index, const char *command);

int valid_username(const char *name); // kiểm tra username có hợp lệ không
int valid_password(const char *password); // kiểm tra password có hợp lệ không

// phải gọi khi mutex đang khóa
int find_account(const char *username, Account *result); // tìm account bằng username, gán account tìm được vào địa chỉ được truyền vào
int add_account(const Account *acc); // thêm account vào file users.txt
int get_rank(int score);
int is_online(const char *username);
int find_client_by_username(const char *username);  // trả về index, -1 nếu không có
Challenge *find_challenge(int id);   // NULL nếu không có
Challenge *add_challenge(int sender, int receiver);      // NULL nếu hết chỗ
int cancel_challenges_to(int receiver, int sockets[]); 
Match *create_match(int sender, int receiver);
Match *find_match(int index);

// hạn chế gọi khi mutex đang khóa 
void handle_wrong_state(int client_socket, SessionState state, SessionState current_state);

#define SEND_OK 0
#define SEND_ERROR -1
int send_message(int client_socket, const char *message) {
    size_t length = strlen(message);
    size_t total_sent = 0;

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

    if(listen(server_socket, 5) == -1) {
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
            char *message = "ERR server is full\n";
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
            char *message = "ERR server cannot allocate memory for client\n";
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
            char *message = "ERR server cannot create thread for client\n";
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

void* handle_client(void *arg) {
    ClientSession *session = (ClientSession *) arg;
    char command[BUFFER];
    while(1) {
        int result = read_message(session->client_socket, command, sizeof(command));
        if(result == READ_OK) {
            printf("Client %d sent: %s\n", session->client_socket, command);
            fflush(stdout);
            handle_command(session->array_index, command);
        }
        else if(result == READ_TOO_LONG) {
            if(send_message(session->client_socket, "ERR command too long, max length 1023\n") == -1) break;
        }
        else if(result == READ_INVALID_MESSAGE) {
            if(send_message(session->client_socket, "ERR command had invalid \\0\n") == -1) break;
        }
        // Nghĩa là nếu result là READ_ERROR hay READ_DISCONNECTED thì sẽ dừng client luôn
        else break;
    }
    int cancelled[MAX_CHALLENGES];

    pthread_mutex_lock(&lock);

    // Hủy các lời mời gửi đến người vừa thoát.
    int n_cancelled = cancel_challenges_to(
        session->array_index,
        cancelled
    );

    // Xóa lời mời do người vừa thoát gửi đi.
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (challenges[i].id != 0 &&
            challenges[i].sender == session->array_index) {
            challenges[i].id = 0;
        }
    }

    clients[session->array_index] = NULL;

    pthread_mutex_unlock(&lock);

    for (int i = 0; i < n_cancelled; i++) {
        send_message(cancelled[i], "CANCELLED\n");
    }
    close(session->client_socket);
    free(session);
    return NULL;
}

void handle_command(int index, const char *command) {
    if (strncmp(command, "REGISTER ", 9) == 0) {
        handle_register(index, command);
    }
    else if(strncmp(command, "LOGIN ", 6) == 0) {
        handle_login(index, command);
    }
    else if(strcmp(command, "LOGOUT") == 0) {
        handle_logout(index);
    }
    else if(strcmp(command, "LIST") == 0) {
        handle_list(index);
    }
    else if (strncmp(command, "CHALLENGE ", 10) == 0) {
        handle_challenge(index, command);
    }
    else if (strncmp(command, "CANCEL ", 7) == 0) {
        handle_cancel(index, command);
    }
    else if (strncmp(command, "DENY ", 5) == 0) {
        handle_deny(index, command);
    }
    else if (strncmp(command, "ACCEPT ", 7) == 0) {
        handle_accept(index, command);
    }
    else {
        send_message(clients[index]->client_socket, "204 UNKNOWN COMMAND\n");
    }
}

void handle_wrong_state(int client_socket, SessionState state, SessionState current_state) {
    // Dùng current_state thay vì lấy giá trị trực tiếp từ mảng
    // Vì ko dùng mutex nên có thể giá trị thật của client đã bị thay đổi khi gọi hàm
    if(current_state == state) {
        return;
    }
    if(state == CONNECTED) {
        send_message(client_socket, "206 ALREADY LOGGED IN\n");
        return;
    }
    if(state == FREE) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT AUTHENTICATED\n");
            return;
        }
        if(current_state == INVITING) {
            send_message(client_socket, "214 ALREADY INVITING\n");
            return;
        }
        if(current_state == INGAME) {
            send_message(client_socket, "210 ALREADY IN GAME\n");
            return;
        }
    }
    if(state == INVITING) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT AUTHENTICATED\n");
            return;
        }
        if(current_state == FREE) {
            send_message(client_socket, "218 NOT INVITING\n");
            return;
        }
        if(current_state == INGAME) {
            send_message(client_socket, "210 ALREADY IN GAME\n");
            return;
        }
    }
    if(state == INGAME) {
        if(current_state == CONNECTED) {
            send_message(client_socket, "209 NOT AUTHENTICATED\n");
            return;
        }
        if(current_state == FREE) {
            send_message(client_socket, "219 NOT IN GAME\n");
            return;
        }
        if(current_state == INVITING) {
            send_message(client_socket, "219 NOT IN GAME\n");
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
        send_message(client_socket, "203 SYNTAX ERROR\n");
        return;
    }
    if (!valid_username(acc.username)) {
        send_message(client_socket, "201 INVALID USERNAME\n");
        return;
    }
    if (!valid_password(acc.password)) {
        send_message(client_socket, "202 INVALID PASSWORD\n");
        return;
    }
    acc.score = 0;  // mặc định 0 điểm

    const char *reply;
    pthread_mutex_lock(&lock);
    if (find_account(acc.username, NULL)) {
        reply = "200 USERNAME IN USE\n";
    } else if (add_account(&acc) == -1) {
        reply = "999 UNKNOWN ERROR\n";
    } else {
        reply = "100 OK\n";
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
        send_message(clients[index]->client_socket, "203 SYNTAX ERROR\n");
        return;
    }
    char reply[64];
    Account acc;
    pthread_mutex_lock(&lock);
    if (!find_account(username, &acc) || strcmp(acc.password, password) != 0) {
        pthread_mutex_unlock(&lock);
        send_message(clients[index]->client_socket, "205 WRONG USERNAME OR PASSWORD\n");
    } 
    else if (is_online(username)) {
        pthread_mutex_unlock(&lock);
        send_message(clients[index]->client_socket, "207 ACCOUNT IN USE\n");
    } 
    else {
        strcpy(clients[index]->username, username);
        int rank = get_rank(acc.score);
        clients[index]->state = FREE;
        clients[index]->score = acc.score;
        pthread_mutex_unlock(&lock);
        snprintf(reply, sizeof(reply), "100 OK %d %d\n", acc.score, rank);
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
    int cancelled[MAX_CHALLENGES];

    pthread_mutex_lock(&lock);

    int state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }

    // Hủy lời mời gửi, đưa người gửi về FREE.
    int n_cancelled = cancel_challenges_to(index, cancelled);

    clients[index]->state = CONNECTED;
    clients[index]->username[0] = '\0';
    clients[index]->score = -1;

    pthread_mutex_unlock(&lock);

    send_message(my_socket, "100 OK\n");

    for (int i = 0; i < n_cancelled; i++) {
        send_message(cancelled[i], "CANCELLED\n");
    }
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
    snprintf(reply[0], sizeof(reply[0]), "Available players: %d\n", count);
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
        send_message(my_socket, "203 SYNTAX ERROR\n");
        return;
    }

    char ok[64], msg[BUFFER], my_name[NAME_LEN];
    const char *reply;
    int cancelled[MAX_CHALLENGES], n_cancelled = 0;
    int target_socket = -1, challenge_id = 0;

    pthread_mutex_lock(&lock);
    int state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }
    strcpy(my_name, clients[index]->username);
    int target = find_client_by_username(target_name);

    if (strcmp(target_name, my_name) == 0) {
        reply = "208 SELF CHALLENGE\n";
    } else if (target == -1) {
        // không online: có tài khoản thì 211, không có thì 212
        reply = find_account(target_name, NULL) ? "211 PLAYER OFFLINE\n" : "212 UNKNOWN USERNAME\n";
    } else if (clients[target]->state == INVITING) {
        reply = "215 PLAYER INVITING\n";
    } else if (clients[target]->state == INGAME) {
        reply = "217 PLAYER IN GAME\n";
    } else if (abs(get_rank(clients[index]->score) - get_rank(clients[target]->score)) > 10) {
        reply = "213 RANK INVALID\n";
    } else {
        Challenge *c = add_challenge(index, target);
        if (c == NULL) {
            reply = "999 UNKNOWN ERROR\n";
        } else {
            clients[index]->state = INVITING;
            challenge_id = c->id;
            target_socket = clients[target]->client_socket;
            //gửi lời mời thì hủy mọi lời mời đang gửi tới mình
            n_cancelled = cancel_challenges_to(index, cancelled);
            snprintf(ok, sizeof(ok), "100 OK %d\n", challenge_id);
            reply = ok;
        }
    }
    pthread_mutex_unlock(&lock);

    send_message(my_socket, reply);
    if (target_socket != -1) {
        snprintf(msg, sizeof(msg), "INVITE %d %s\n", challenge_id, my_name);
        send_message(target_socket, msg);
    }
    for (int i = 0; i < n_cancelled; i++) {
        send_message(cancelled[i], "CANCELLED\n");
    }
}

// CANCEL <challenge_id>
void handle_cancel(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    int id;
    if (sscanf(command, "CANCEL %d", &id) != 1) {
        send_message(my_socket, "203 SYNTAX ERROR\n");
        return;
    }

    const char *reply;
    int receiver_socket = -1;

    pthread_mutex_lock(&lock);
    int state = clients[index]->state;
    if (state != INVITING) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, INVITING, state);
        return;
    }
    Challenge *c = find_challenge(id);
    if (c == NULL) {
        reply = "216 UNKNOWN CHALLENGE\n";
    } else if (c->sender != index) {
        reply = "222 NOT CHALLENGE SENDER\n";
    } else {
        ClientSession *receiver = clients[c->receiver];
        if (receiver != NULL) {
            receiver_socket = receiver->client_socket;
        }

        c->id = 0;
        clients[index]->state = FREE;
        reply = "100 OK\n";
    }
    pthread_mutex_unlock(&lock);

    send_message(my_socket, reply);
    if (receiver_socket != -1) {
        send_message(receiver_socket, "CANCELLED\n");
    }
}

// DENY <challenge_id>
void handle_deny(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    int id;

    if (sscanf(command, "DENY %d", &id) != 1) {
        send_message(my_socket, "203 SYNTAX ERROR\n");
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

    Challenge *c = find_challenge(id);

    if (c == NULL) {
        reply = "216 UNKNOWN CHALLENGE\n";
    } else if (c->receiver != index) {
        reply = "223 NOT CHALLENGE RECEIVER\n";
    } else {
        ClientSession *sender = clients[c->sender];

        if (sender != NULL) {
            sender->state = FREE;
            sender_socket = sender->client_socket;
        }

        c->id = 0;
        reply = "100 OK\n";
    }

    pthread_mutex_unlock(&lock);

    send_message(my_socket, reply);

    if (sender_socket != -1) {
        send_message(sender_socket, "CANCELLED\n");
    }
}

// ACCEPT <challenge_id>
void handle_accept(int index, const char *command) {
    int my_socket = clients[index]->client_socket;
    int id;
    char extra;

    if (sscanf(command, "ACCEPT %d %c", &id, &extra) != 1) {
        send_message(my_socket, "203 SYNTAX ERROR\n");
        return;
    }

    pthread_mutex_lock(&lock);

    SessionState state = clients[index]->state;
    if (state != FREE) {
        pthread_mutex_unlock(&lock);
        handle_wrong_state(my_socket, FREE, state);
        return;
    }

    Challenge *c = find_challenge(id);
    const char *error = NULL;

    if (c == NULL) {
        error = "216 UNKNOWN CHALLENGE\n";
    } else if (c->receiver != index) {
        error = "223 NOT CHALLENGE RECEIVER\n";
    } else if (clients[c->sender] == NULL ||
               clients[c->sender]->state != INVITING) {
        c->id = 0;
        error = "216 UNKNOWN CHALLENGE\n";
    }

    if (error != NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, error);
        return;
    }

    int sender = c->sender;
    Match *match = create_match(sender, index);

    if (match == NULL) {
        pthread_mutex_unlock(&lock);
        send_message(my_socket, "999 UNKNOWN ERROR\n");
        return;
    }

    c->id = 0;

    int cancelled[2 * MAX_CHALLENGES];
    int count = cancel_challenges_to(index, cancelled);
    count += cancel_challenges_to(sender, cancelled + count);

    clients[sender]->state = INGAME;
    clients[index]->state = INGAME;

    send_message(my_socket, "100 OK\n");
    send_message(clients[sender]->client_socket, "ACCEPTED\n");

    char message[128];

    snprintf(message, sizeof(message), "START %d X %s %d\n",
             match->id, clients[index]->username, BOARD_SIZE);
    send_message(clients[sender]->client_socket, message);

    snprintf(message, sizeof(message), "START %d O %s %d\n",
             match->id, clients[sender]->username, BOARD_SIZE);
    send_message(my_socket, message);

    for (int i = 0; i < count; i++) {
        send_message(cancelled[i], "CANCELLED\n");
    }

    pthread_mutex_unlock(&lock);
}

Challenge *find_challenge(int id) {
    if (id <= 0) return NULL;  // id = 0 là ô trống, không được khớp
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (challenges[i].id == id) {
            return &challenges[i];
        }
    }
    return NULL;
}

Challenge *add_challenge(int sender, int receiver) {
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (challenges[i].id == 0) {
            challenges[i].id = next_challenge_id++;
            challenges[i].sender = sender;
            challenges[i].receiver = receiver;
            return &challenges[i];
        }
    }
    return NULL;
}

// Ghi socket của những người gửi bị hủy vào sockets[], trả về số lượng.
// Gửi thông báo cho họ SAU KHI mở khóa.
int cancel_challenges_to(int receiver, int sockets[]) {
    int n = 0;
    for (int i = 0; i < MAX_CHALLENGES; i++) {
        if (challenges[i].id != 0 && challenges[i].receiver == receiver) {
            ClientSession *s = clients[challenges[i].sender];
            if (s != NULL) {
                s->state = FREE;
                sockets[n++] = s->client_socket;
            }
            challenges[i].id = 0;
        }
    }
    return n;
}

Match *create_match(int sender, int receiver) {
    for (int i = 0; i < MAX_MATCHES; i++) {
        if (!matches[i].active) {
            Match *match = &matches[i];

            memset(match, 0, sizeof(*match));
            match->active = 1;
            match->id = next_match_id++;
            match->players[0] = sender;
            match->players[1] = receiver;

            return match;
        }
    }
    return NULL;
}

Match *find_match(int index) {
    for (int i = 0; i < MAX_MATCHES; i++) {
        if (matches[i].active &&
            (matches[i].players[0] == index ||
             matches[i].players[1] == index)) {
            return &matches[i];
        }
    }
    return NULL;
}