#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <string.h>
#include <ctype.h>
#define MAX_CLIENTS 32
#define MAX_PRODUCTS 32

typedef struct client_list{
    int client;
    char username[64];
    int joined;
    struct client_list *next;
} client_list;

typedef struct product{
    char id[4];
    char username[64];
    int price;
    int available;
} product;

char username[MAX_CLIENTS][64];
product product_list[MAX_PRODUCTS];

int client_count = 0;
client_list *client_head = NULL;
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void *handle_client(void *arg);
void add_client(int client_socket);
void remove_client(int client_socket);
int check_account_valid(const char *username);
void set_username(int client_socket, const char *username);

int main(int argc, char* argv[]){
    // if(argc != 2) {
    //     printf("Correct syntax: ./server <port>");
    //     return 1;
    // }
    // Create a socket
    int server_socket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in server_addr;
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(atoi(argv[1]));
    server_addr.sin_port = htons(8080);
    server_addr.sin_addr.s_addr = INADDR_ANY;
    bind(server_socket, (struct sockaddr *)&server_addr, sizeof(server_addr));
    listen(server_socket, 32);
    setsockopt(server_socket, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));

    while (1) {
        // Accept a client connection
        int client_socket = accept(server_socket, NULL, NULL);
        pthread_mutex_lock(&lock);
        if(client_count >= MAX_CLIENTS) {
            pthread_mutex_unlock(&lock);
            char* message = "503 SERVER BUSY\n";
            send(client_socket, message, sizeof(message), 0);
            continue;
        }
        add_client(client_socket);
        char* message = "200 OK\n";
        send(client_socket, message, sizeof(message), 0);
        pthread_mutex_unlock(&lock);
        pthread_t thread;
        pthread_create(&thread, NULL, handle_client, &client_socket);
        pthread_detach(thread);
    }
    return 0;
}

void *handle_client(void *arg){
    int client_socket = *(int *)arg;
    char buffer[1024];
    char response[1024];
    while(1){
        memset(response, 0, sizeof(response));
        memset(buffer, 0, sizeof(buffer));
        int bytes_received = recv(client_socket, buffer, sizeof(buffer), 0);
        if(bytes_received <= 0){
            printf("Client disconnected or error occurred.\n");
            break;
        }
        if (strncmp(buffer, "LOGIN ", 6) == 0){
            char *username = buffer + 6;
            username[strcspn(username, "\r\n")] = '\0';
            pthread_mutex_lock(&lock);
            if(!check_account_valid(username)) {
                pthread_mutex_unlock(&lock);
                strcpy(response, "403 INVALID ACCOUNT\n");
                send(client_socket, response, strlen(response), 0);
                continue;
            }
            set_nickname(client_socket, username);
            pthread_mutex_unlock(&lock);
            strcpy(response, "200 OK\n");
            send(client_socket, response, strlen(response), 0);
        } else if (strncmp(buffer, "LIST", 4) == 0){
            pthread_mutex_lock(&lock);
            char* username = get_username(client_socket);
            product available_list[MAX_PRODUCTS];
            pthread_mutex_unlock(&lock);
        } else if (strncmp(buffer, "QUIT", 4) == 0){
            pthread_mutex_lock(&lock);
            char* nickname = get_nickname(client_socket);
            if(nickname == NULL || op == client_socket) {
                pthread_mutex_unlock(&lock);
                send(client_socket, "999 UNKNOWN ERROR\n", 18, 0);
                continue;
            }
            client_list *current = client_head;
            snprintf(response, sizeof(response), "QUIT %s\n", nickname);
            while(current != NULL){
                if(current->client != client_socket && current->joined) {
                    send(current->client, response, strlen(response), 0);
                }
                else if(current->client == client_socket) 
                {
                    current->nickname[0] = '\0'; // Initialize nickname to empty string
                    current->joined = 0;
                }
                current = current->next;
            }
            pthread_mutex_unlock(&lock);
            send(client_socket, "100 OK\n", 7, 0);
        }
    }

    pthread_mutex_lock(&lock);
    remove_client(client_socket);
    pthread_mutex_unlock(&lock);

    close(client_socket);
    
    return NULL;
}

void add_client(int client_socket){
    client_list *new_client = (client_list *)malloc(sizeof(client_list));
    client_count++;
    new_client->client = client_socket;
    new_client->next = client_head;
    new_client->username[0] = '\0'; // Initialize nickname to empty string
    new_client->joined = 0;
    client_head = new_client;
    while(new_client->next != NULL){
        printf("[%d] -> ", new_client->client);
        new_client = new_client->next;  
    }
    printf("[%d]\n", new_client->client);
}

void remove_client(int client_socket){
    if(client_head == NULL) return;

    if(client_head->client == client_socket){
        client_list *temp = client_head;
        client_head = client_head->next;
        free(temp);
        return;
    }

    client_list *current = client_head;
    while(current->next != NULL && current->next->client != client_socket){
        current = current->next;
    }

    if(current->next != NULL){
        client_list *temp = current->next;
        current->next = current->next->next;
        free(temp);
    }
    
    while(current != NULL){
        printf("[%d] -> ", current->client);
        current = current->next;  
    }
}

void set_username(int client_socket, const char *username){
    client_list *current = client_head;
    while(current != NULL){
        if(current->client == client_socket){
            strncpy(current->username, username, sizeof(current->username) - 1);
            current->username[sizeof(current->username) - 1] = '\0'; // Ensure null-termination
            current->joined = 1;
            break;
        }
        current = current->next;
    }
}

int check_account_valid(const char* username) {
    for(int i = 0; i < 32)
}

char* get_nickname(int client_socket){
    client_list *current = client_head;
    while(current != NULL){
        if(current->client == client_socket && current->joined){
            return current->nickname;
        }
        current = current->next;
    }
    return NULL; // Return NULL if the client is not found
}

int check_nickname(int client_socket, const char *nickname){
    int i = 0;
    while(nickname[i] != '\0') {
        if(!isalnum(nickname[i])) return 201;
        i++;
    }
    client_list *current = client_head;
    while(current != NULL){
        if(current->client != client_socket) {
            if( current->joined && current->nickname != NULL && strcmp(current->nickname, nickname) == 0) return 200;
        }
        else if(current->joined) return 999;
        current = current->next;
    }
    return 100;
}

client_list *find_client(const char *nickname) {
    client_list *current = client_head;
    while(current != NULL){
        if(current->nickname != NULL && current->joined && strcmp(current->nickname, nickname) == 0) return current;
        current = current->next;
    }
    return NULL;
}
