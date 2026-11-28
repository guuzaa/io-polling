#include <arpa/inet.h>
#include <pthread.h>
#include <sys/time.h>

#include "common.h"

#define IO_TIMEOUT_SEC 5
#define REPLY_PREFIX "Hello stranger!"

typedef struct {
    int id;
    int port;
    int succeeded;
    char error[256];
} client_task;

static void set_io_timeout(int sockfd) {
    struct timeval timeout = {.tv_sec = IO_TIMEOUT_SEC, .tv_usec = 0};
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
}

static void* run_client(void* arg) {
    client_task* task = (client_task*)arg;
    task->succeeded = 0;

    int sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        snprintf(task->error, sizeof(task->error), "socket: %s", strerror(errno));
        return NULL;
    }
    set_io_timeout(sockfd);

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(task->port),
    };
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);

    if (connect(sockfd, (struct sockaddr*)&address, sizeof(address)) != 0) {
        snprintf(task->error, sizeof(task->error), "connect: %s", strerror(errno));
        close(sockfd);
        return NULL;
    }

    char message[64];
    int message_len = snprintf(message, sizeof(message), "ping from client %d\n", task->id);
    if (send(sockfd, message, message_len, 0) != message_len) {
        snprintf(task->error, sizeof(task->error), "send: %s", strerror(errno));
        close(sockfd);
        return NULL;
    }

    char reply[RECV_BUFFER_SIZE];
    size_t total = 0;
    while (total < sizeof(reply) - 1) {
        ssize_t received = recv(sockfd, reply + total, sizeof(reply) - 1 - total, 0);
        if (received < 0) {
            snprintf(task->error, sizeof(task->error), "recv: %s", strerror(errno));
            close(sockfd);
            return NULL;
        }
        if (received == 0) break; /* server closed the connection */
        total += received;
        if (memchr(reply + total - received, '\n', received)) break;
    }
    close(sockfd);

    if (total == 0) {
        snprintf(task->error, sizeof(task->error), "empty reply");
        return NULL;
    }
    reply[total] = '\0';

    if (strncmp(reply, REPLY_PREFIX, strlen(REPLY_PREFIX)) != 0) {
        snprintf(task->error, sizeof(task->error), "unexpected reply: %s", reply);
        return NULL;
    }

    task->succeeded = 1;
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Invalid argument\n");
        fprintf(stderr, "Usage: %s PORT CONCURRENCY\n", argv[0]);
        return 1;
    }

    const int port = atoi(argv[1]);
    const int concurrency = atoi(argv[2]);
    if (port <= 0 || port > 65535 || concurrency <= 0) {
        fprintf(stderr, "Invalid argument: PORT must be in [1, 65535], CONCURRENCY must be > 0\n");
        return 1;
    }

    struct sigaction action = {.sa_handler = SIG_IGN};
    sigaction(SIGPIPE, &action, NULL);

    client_task* tasks = (client_task*)calloc(concurrency, sizeof(client_task));
    pthread_t* threads = (pthread_t*)calloc(concurrency, sizeof(pthread_t));
    if (tasks == NULL || threads == NULL) {
        fprintf(stderr, "Failed to allocate %d client tasks\n", concurrency);
        free(tasks);
        free(threads);
        return 1;
    }

    int started = 0;
    for (int i = 0; i < concurrency; ++i) {
        tasks[i].id = i;
        tasks[i].port = port;
        int rc = pthread_create(&threads[i], NULL, run_client, &tasks[i]);
        if (rc != 0) {
            fprintf(stderr, "pthread_create failed for client %d: %s\n", i, strerror(rc));
            break;
        }
        ++started;
    }

    int succeeded = 0;
    for (int i = 0; i < started; ++i) {
        pthread_join(threads[i], NULL);
        if (tasks[i].succeeded) {
            ++succeeded;
        } else {
            fprintf(stderr, "client %d failed: %s\n", i, tasks[i].error);
        }
    }

    printf("%d/%d requests succeeded\n", succeeded, started);
    free(tasks);
    free(threads);

    return (succeeded == concurrency) ? 0 : 1;
}
