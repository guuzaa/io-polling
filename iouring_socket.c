#include <liburing.h>

#include "common.h"

/*
 * io_uring example (Linux only, requires liburing).
 *
 * io_uring is the successor of epoll: instead of a syscall per event
 * notification (epoll_wait) it uses two lock-free rings shared between user
 * space and the kernel:
 *
 *   SQ (submission queue) - you put "requests" (SQEs) here: accept, recv, send
 *   CQ (completion queue) - the kernel puts "results" (CQEs) here when done
 *
 * With epoll you ask "which fds are ready?" and then do the I/O yourself.
 * With io_uring you tell the kernel "do this read/write/accept for me" and
 * get the result back. The whole accept/read/reply cycle needs no syscall
 * per step other than submitting and reaping the ring.
 */

#define RING_SIZE 32
#define MAX_CLIENTS 64

enum op_type { OP_ACCEPT, OP_RECV, OP_SEND };

struct client {
    int fd;
    char buffer[RECV_BUFFER_SIZE];
};

static struct client clients[MAX_CLIENTS];
static const char* reply_msg = "Hello stranger! Thanks for the message!\n";

/*
 * CQE user_data is an opaque 64-bit value you attach to the SQE and get back
 * in the matching CQE. Here it encodes (operation, client slot) so the event
 * loop knows what the result refers to.
 */
static uint64_t make_user_data(enum op_type op, int slot) {
    return ((uint64_t)op << 32) | (uint32_t)slot;
}

static enum op_type user_data_op(uint64_t user_data) {
    return (enum op_type)(user_data >> 32);
}

static int user_data_slot(uint64_t user_data) {
    return (int)(uint32_t)user_data;
}

/*
 * Building and submitting a request is always the same three steps:
 *   1. io_uring_get_sqe  - get a free Submission Queue Entry
 *   2. io_uring_prep_*   - fill it in (the operation and its arguments)
 *   3. io_uring_submit   - hand the entries to the kernel
 *
 * sqe->user_data is echoed back in the completion CQE.
 */
static int submit_accept(struct io_uring* ring, int listen_sockfd) {
    struct io_uring_sqe* sqe = io_uring_get_sqe(ring);
    if (sqe == NULL) return -ENOBUFS;
    io_uring_prep_accept(sqe, listen_sockfd, NULL, NULL, 0);
    sqe->user_data = make_user_data(OP_ACCEPT, 0);
    return io_uring_submit(ring);
}

static int submit_recv(struct io_uring* ring, int slot) {
    struct client* client = &clients[slot];
    struct io_uring_sqe* sqe = io_uring_get_sqe(ring);
    if (sqe == NULL) return -ENOBUFS;
    /* The buffer must stay valid until the request completes, hence per-slot */
    io_uring_prep_recv(sqe, client->fd, client->buffer, sizeof(client->buffer), 0);
    sqe->user_data = make_user_data(OP_RECV, slot);
    return io_uring_submit(ring);
}

static int submit_send(struct io_uring* ring, int slot) {
    struct client* client = &clients[slot];
    struct io_uring_sqe* sqe = io_uring_get_sqe(ring);
    if (sqe == NULL) return -ENOBUFS;
    /* reply_msg is a string literal, so it is valid for as long as needed */
    io_uring_prep_send(sqe, client->fd, reply_msg, strlen(reply_msg), 0);
    sqe->user_data = make_user_data(OP_SEND, slot);
    return io_uring_submit(ring);
}

static void close_client(int slot) {
    printf("Closing connection with client with socket fd: %d\n", clients[slot].fd);
    close(clients[slot].fd);
    clients[slot].fd = UNUSED_FD;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Invalid argument\n");
        fprintf(stderr, "Usage: %s PORT\n", argv[0]);
        return 1;
    }
    /*
     * Override the default handling of the SIGPIPE.
     * This can be done either with signal(2) or sigaction(2)
     * Note that Linux manual discourages using signal(2) and encourages sigaction(2) instead.
     *
     * From signal(2)
     *    > The behavior of signal() varies across UNIX versions, and has also
     *    > varied historically across different versions of Linux.  Avoid its
     *    > use: use sigaction(2) instead.
     *
     * Alternatively signal(SIGPIPE, SIG_IGN) could have been used.
     */
    struct sigaction action = {.sa_handler = SIG_IGN};
    sigaction(SIGPIPE, &action, NULL);

    const int port = atoi(argv[1]);
    /*
     * Configure the IP4 address family
     * sin_port has to be in network byte order (big-endian).
     * Remember that ports below 1024 are privileged and only process with
     * CAP_NET_BIND_SERVICE cab bind to such port (See Linux capabilities(7)).
     */
    struct sockaddr_in socket_address;
    socket_address.sin_family = AF_INET;
    socket_address.sin_port = htons(port);
    socket_address.sin_addr.s_addr = htonl(INADDR_ANY);

    int sockfd = PRINT_CALL_RESULT(
        socket(AF_INET, SOCK_STREAM, 0)); /* Create a socket for internet communication */
    PRINT_CALL_RESULT(setsockopt(sockfd, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int)));

    PRINT_CALL_RESULT(bind(sockfd, (struct sockaddr*)&socket_address, sizeof(socket_address)));
    PRINT_CALL_RESULT(
        listen(sockfd, 128)); /* TODO: What is the best value of backlog in this case? */

    for (int i = 0; i < MAX_CLIENTS; ++i) clients[i].fd = UNUSED_FD;

    /*
     * Create the two rings (SQ and CQ) in one go. The kernel also maps them
     * into user space here, so submitting/reaping events does not have to
     * cross into the kernel for every single request.
     */
    struct io_uring ring;
    int rc = io_uring_queue_init(RING_SIZE, &ring, 0);
    if (rc < 0) {
        fprintf(stderr, "io_uring_queue_init\tError: %s\n", strerror(-rc));
        return 1;
    }

    /* Arm the first accept: whenever a client connects, a CQE will show up */
    submit_accept(&ring, sockfd);

    printf("Server is listening on port %d\n", port);

    while (1) {
        struct io_uring_cqe* cqe;
        rc = io_uring_wait_cqe(&ring, &cqe); /* block until a completion arrives */
        if (rc < 0) {
            fprintf(stderr, "io_uring_wait_cqe\tError: %s\n", strerror(-rc));
            break;
        }

        /*
         * cqe->res is the result of the operation:
         *   >= 0  - success (bytes transferred, or the accepted fd)
         *   <  0  - error, the value is -errno
         * Note it is *not* errno(3), strerror(-cqe->res) is the right call.
         */
        const int res = cqe->res;
        const enum op_type op = user_data_op(cqe->user_data);
        const int slot = user_data_slot(cqe->user_data);
        io_uring_cqe_seen(&ring, cqe); /* mark the CQE as consumed */

        switch (op) {
            case OP_ACCEPT: {
                if (res < 0) {
                    fprintf(stderr, "accept\tError: %s\n", strerror(-res));
                    submit_accept(&ring, sockfd); /* keep listening anyway */
                    break;
                }

                int free_slot = -1;
                for (int i = 0; i < MAX_CLIENTS; ++i) {
                    if (clients[i].fd == UNUSED_FD) {
                        free_slot = i;
                        break;
                    }
                }
                if (free_slot < 0) {
                    fprintf(stderr, "No free client slots, rejecting fd %d\n", res);
                    close(res);
                    break;
                }

                clients[free_slot].fd = res;
                printf("Accepting new incoming connection, client socket fd: %d\n", res);

                submit_recv(&ring, free_slot);
                /*
                 * Unlike select/poll/epoll there is no "watch the listening
                 * socket" state to maintain: just queue another accept and the
                 * kernel keeps accepting in parallel with the reads/replies.
                 */
                submit_accept(&ring, sockfd);
                break;
            }
            case OP_RECV: {
                struct client* client = &clients[slot];
                if (res > 0) {
                    printf("Receiving data from the client with socket fd: %d\n", client->fd);
                    printf("Received message: ");
                    fwrite(client->buffer, res, 1, stdout);
                    submit_send(&ring, slot);
                } else {
                    if (res < 0) fprintf(stderr, "recv\tError: %s\n", strerror(-res));
                    close_client(slot);
                }
                break;
            }
            case OP_SEND: {
                struct client* client = &clients[slot];
                if (res < 0) {
                    fprintf(stderr, "send\tError: %s\n", strerror(-res));
                    close_client(slot);
                    break;
                }
                /* The reply went out, wait for the next message on this fd */
                submit_recv(&ring, slot);
                break;
            }
        }
    }

    io_uring_queue_exit(&ring);
    return 1;
}
