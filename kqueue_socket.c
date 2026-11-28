#include <string.h>
#include <sys/event.h>
#include <sys/time.h>

#include "common.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Invalid argument\n");
        fprintf(stderr, "Usage: %s PORT\n", argv[0]);
        return 1;
    }
    struct sigaction action = {.sa_handler = SIG_IGN};
    sigaction(SIGPIPE, &action, NULL);

    const int port = atoi(argv[1]);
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

    /*
     * kqueue(2) is the BSD/macOS counterpart of Linux's epoll.
     *
     * Unlike select(2)/poll(2), the set of monitored descriptors is *not* passed
     * on every call. Instead descriptors are registered upfront with kevent(2)
     * (the "change list") and only *new* events are returned on every call
     * (the "event list"). So there is no need to rescan a whole bitmap/array,
     * nor to restore a value-result argument like fd_set.
     *
     * kqueue(2) itself does not take a list of descriptors to monitor. That is
     * done by the first argument of kevent(2) (the change list), while the
     * second and third arguments of kevent(2) (the event list) is where the
     * kernel writes new events to.
     */
    int kq = PRINT_CALL_RESULT(kqueue());

    /*
     * EV_SET is a convenience macro for filling in a struct kevent.
     *
     *   ident  - the file descriptor to monitor (i.e. sockfd)
     *   filter - EVFILT_READ is the equivalent of POLLIN/EPOLLIN (data available
     *            to read). There is also EVFILT_WRITE for writability.
     *   flags  - EV_ADD registers the descriptor, so the kernel starts to
     *            report events for it.
     *
     * kevent(2) signature: kevent(kq, changes, nchanges, events, nevents, timeout)
     *
     *   changes/nchanges - descriptors to add/delete/update (registration)
     *   events/nevents   - where the kernel writes *new* events to
     *   timeout           - NULL means block indefinitely (like select(2))
     *
     * Passing NULL for the event list means "only register, don't wait for
     * events yet", hence the 0 for nevents.
     */
    struct kevent change;
    EV_SET(&change, sockfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
    PRINT_CALL_RESULT(kevent(kq, &change, 1, NULL, 0, NULL));

    struct kevent events[MAX_EVENTS];

    printf("Server is listening on port %d\n", port);
    
    char buffer[RECV_BUFFER_SIZE];
    while (1) {
        int num_events = PRINT_CALL_RESULT(kevent(kq, NULL, 0, events, MAX_EVENTS, NULL));
        printf("kevent returned %d new events\n", num_events);

        for (int i = 0; i < num_events; ++i) {
            /*
             * ident is of type uintptr_t and holds the file descriptor the event
             * belongs to (for socket descriptors, at least). This is analogous
             * to epoll's event.data.fd.
             */
            const int fd = (int)events[i].ident;

            if (fd == sockfd) { /* the server's socket */
                printf("Accepting new incoming connection\n");
                int client_sockfd = PRINT_CALL_RESULT(accept(sockfd, NULL, NULL));

                EV_SET(&change, client_sockfd, EVFILT_READ, EV_ADD, 0, 0, NULL);
                PRINT_CALL_RESULT(kevent(kq, &change, 1, NULL, 0, NULL));
            } else {
                printf("Receiving data from the client with socket fd: %d\n", fd);
                memset(buffer, 0, sizeof(buffer));
                ssize_t recv_buff_len = read(fd, buffer, sizeof(buffer));

                if (recv_buff_len > 0) {
                    printf("Received message: ");
                    fwrite(buffer, recv_buff_len, 1, stdout);

                    const char* msg = "Hello stranger! Thanks for the message!\n";
                    write(fd, msg, strlen(msg) * sizeof(char));
                }

                if (recv_buff_len < 1) {
                    printf("Closing connection with client with socket fd: %d\n", fd);
                    /*
                     * Closing an fd automatically removes it from the kqueue,
                     * but an explicit EV_DELETE keeps the registration cleanup
                     * obvious (and is required if you only want to stop
                     * monitoring without closing the descriptor).
                     */
                    EV_SET(&change, fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
                    kevent(kq, &change, 1, NULL, 0, NULL);
                    close(fd);
                }
            }
        }
    }

    return 0;
}
