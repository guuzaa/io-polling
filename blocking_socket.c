#include "common.h"
#include <string.h>

/*
 * The simplest possible server: blocking I/O, one connection at a time.
 *
 * While a client is being served (read/write on its socket) the server is not
 * able to accept new connections or read from already accepted ones. This is
 * the baseline that select/poll/epoll/kqueue exist to improve upon.
 */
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

    printf("Server is listening on port %d\n", port);

    /*
     * accept(2) blocks until a new connection arrives. Note that this is a
     * *single* thread that handles each connection to completion before
     * looking at the listening socket again.
     */
    char buffer[RECV_BUFFER_SIZE];
    while (1) {
        printf("Waiting for a new incoming connection\n");
        int client_sockfd = PRINT_CALL_RESULT(accept(sockfd, NULL, NULL));
        printf("Accepted a connection, client socket fd: %d\n", client_sockfd);

        /*
         * Serve this connection to completion before accepting the next one:
         * read(2) blocks until the client sends something, we answer, and
         * loop. Once the client closes its side (or an error occurs), read
         * returns <= 0, we close the connection and only then go back to
         * accept(2).
         */
        while (1) {
            printf("Receiving data from the client with socket fd: %d\n", client_sockfd);
            memset(&buffer, 0, sizeof(buffer));
            ssize_t recv_buff_len = read(client_sockfd, buffer, sizeof(buffer));

            if (recv_buff_len > 0) {
                printf("Received message: ");
                fwrite(buffer, recv_buff_len, 1, stdout);

                const char* msg = "Hello stranger! Thanks for the message!\n";
                write(client_sockfd, msg, strlen(msg) * sizeof(char));
            }

            if (recv_buff_len < 1) break;
        }

        printf("Closing connection with client with socket fd: %d\n", client_sockfd);
        close(client_sockfd);
    }

    return 0;
}
