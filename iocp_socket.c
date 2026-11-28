/*
 * IOCP example (Windows only).
 *
 * IOCP (I/O Completion Ports) is the Windows counterpart of epoll/kqueue/
 * io_uring: instead of asking "which sockets are ready?" you hand the kernel
 * an overlapped operation (read/write/accept) and it performs the I/O for
 * you. When the operation finishes, a completion packet is queued to a
 * completion port, and worker threads retrieve those packets with
 * GetQueuedCompletionStatus(3).
 *
 * Key ideas:
 *   - Every pending operation owns its own OVERLAPPED structure. Reusing one
 *     OVERLAPPED for two simultaneous operations is a classic bug.
 *   - The completion key (ULONG_PTR passed to CreateIoCompletionPort) rides
 *     along with every completion, here it carries the client SOCKET.
 *   - This file is self-contained: it does not use common.h because that
 *     header is POSIX-only (unistd.h, sigaction, ...).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma comment(lib, "ws2_32.lib")

#define RECV_BUFFER_SIZE 1024
#define WORKER_THREADS 4

static const char reply_msg[] = "Hello stranger! Thanks for the message!\n";

typedef enum { OP_RECV, OP_SEND } op_type;

/*
 * One instance per *pending* operation, not per connection. The overlapped
 * member must stay alive until the completion packet is retrieved, so it is
 * heap-allocated in post_recv/post_send and freed by the worker.
 */
typedef struct {
    OVERLAPPED overlapped;
    WSABUF buf;
    op_type op;
    SOCKET socket;
    char data[RECV_BUFFER_SIZE];
} io_operation;

static io_operation* alloc_operation(SOCKET socket, op_type op, char* data, DWORD len) {
    io_operation* operation =
        (io_operation*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(io_operation));
    if (operation == NULL) return NULL;
    operation->op = op;
    operation->socket = socket;
    operation->buf.buf = data != NULL ? data : operation->data;
    operation->buf.len = len;
    return operation;
}

/*
 * Queue an overlapped receive. WSARecv on an overlapped socket always
 * reports completion through the completion port, even when the data is
 * already available and the call "succeeds" immediately - there is no need
 * to handle the synchronous case separately.
 */
static void post_recv(SOCKET socket) {
    io_operation* operation = alloc_operation(socket, OP_RECV, NULL, RECV_BUFFER_SIZE);
    if (operation == NULL) {
        closesocket(socket);
        return;
    }

    DWORD flags = 0;
    DWORD received = 0;
    int rc =
        WSARecv(socket, &operation->buf, 1, &received, &flags, &operation->overlapped, NULL);
    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) { /* failed right away, nothing will be queued */
            fprintf(stderr, "WSARecv\tError: %d\n", err);
            closesocket(socket);
            HeapFree(GetProcessHeap(), 0, operation);
        }
    }
}

/* Queue an overlapped send; mirrors post_recv. */
static void post_send(SOCKET socket) {
    io_operation* operation =
        alloc_operation(socket, OP_SEND, (char*)reply_msg, (DWORD)strlen(reply_msg));
    if (operation == NULL) {
        closesocket(socket);
        return;
    }

    DWORD sent = 0;
    int rc =
        WSASend(socket, &operation->buf, 1, &sent, 0, &operation->overlapped, NULL);
    if (rc == SOCKET_ERROR) {
        int err = WSAGetLastError();
        if (err != WSA_IO_PENDING) {
            fprintf(stderr, "WSASend\tError: %d\n", err);
            closesocket(socket);
            HeapFree(GetProcessHeap(), 0, operation);
        }
    }
}

/*
 * Worker loop: block until a completion packet arrives and act on it.
 * Several workers run concurrently, which is how IOCP scales - the kernel
 * hands each completion to one of them.
 */
static DWORD WINAPI worker_thread(LPVOID parameter) {
    HANDLE iocp = (HANDLE)parameter;

    for (;;) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* overlapped = NULL;

        BOOL ok = GetQueuedCompletionStatus(iocp, &bytes, &key, &overlapped, INFINITE);

        /*
         * overlapped == NULL means the completion port itself failed or was
         * closed, not that a specific operation failed.
         */
        if (overlapped == NULL) {
            if (!ok) break;
            continue;
        }

        SOCKET socket = (SOCKET)key;
        io_operation* operation = CONTAINING_RECORD(overlapped, io_operation, overlapped);

        if (!ok || bytes == 0) {
            /* Error, or the peer closed the connection (graceful shutdown) */
            printf("Closing connection with client with socket fd: %llu\n",
                   (unsigned long long)socket);
            closesocket(socket);
            HeapFree(GetProcessHeap(), 0, operation);
            continue;
        }

        if (operation->op == OP_RECV) {
            printf("Receiving data from the client with socket fd: %llu\n",
                   (unsigned long long)socket);
            printf("Received message: ");
            fwrite(operation->data, 1, bytes, stdout);
            HeapFree(GetProcessHeap(), 0, operation);
            post_send(socket);
        } else {
            /* Reply is out, wait for the next message on this connection */
            HeapFree(GetProcessHeap(), 0, operation);
            post_recv(socket);
        }
    }

    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Invalid argument\n");
        fprintf(stderr, "Usage: %s PORT\n", argv[0]);
        return 1;
    }

    WSADATA wsa_data;
    int rc = WSAStartup(MAKEWORD(2, 2), &wsa_data);
    if (rc != 0) {
        fprintf(stderr, "WSAStartup\tError: %d\n", rc);
        return 1;
    }

    const int port = atoi(argv[1]);
    struct sockaddr_in socket_address;
    socket_address.sin_family = AF_INET;
    socket_address.sin_port = htons(port);
    socket_address.sin_addr.s_addr = htonl(INADDR_ANY);

    /*
     * WSA_FLAG_OVERLAPPED is required for overlapped I/O; without it
     * WSARecv/WSASend with an OVERLAPPED would fail.
     */
    SOCKET listen_socket =
        WSASocket(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_OVERLAPPED);
    if (listen_socket == INVALID_SOCKET) {
        fprintf(stderr, "WSASocket\tError: %d\n", WSAGetLastError());
        WSACleanup();
        return 1;
    }

    setsockopt(listen_socket, SOL_SOCKET, SO_REUSEADDR, (const char*)&(int){1}, sizeof(int));

    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(listen_socket, (struct sockaddr*)&address, sizeof(address)) == SOCKET_ERROR) {
        fprintf(stderr, "bind\tError: %d\n", WSAGetLastError());
        closesocket(listen_socket);
        WSACleanup();
        return 1;
    }
    if (listen(listen_socket, 128) == SOCKET_ERROR) {
        fprintf(stderr, "listen\tError: %d\n", WSAGetLastError());
        closesocket(listen_socket);
        WSACleanup();
        return 1;
    }

    /*
     * Create the completion port. Passing INVALID_HANDLE_VALUE creates the
     * port without associating a file yet; the last argument is the number
     * of worker threads the OS may run simultaneously for this port.
     */
    HANDLE iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, WORKER_THREADS);
    if (iocp == NULL) {
        fprintf(stderr, "CreateIoCompletionPort\tError: %lu\n", GetLastError());
        closesocket(listen_socket);
        WSACleanup();
        return 1;
    }

    for (int i = 0; i < WORKER_THREADS; ++i) {
        HANDLE thread = CreateThread(NULL, 0, worker_thread, iocp, 0, NULL);
        if (thread == NULL) {
            fprintf(stderr, "CreateThread\tError: %lu\n", GetLastError());
            return 1;
        }
        CloseHandle(thread); /* we never join; threads live for the process lifetime */
    }

    printf("Server is listening on port %d\n", port);

    /*
     * accept() itself is still blocking here - a fully asynchronous accept
     * would use AcceptEx. Once a connection is accepted it is associated
     * with the completion port (the client socket is the completion key)
     * and its first receive is queued. From then on the worker threads do
     * all the reading and writing; this loop just keeps accepting.
     */
    while (1) {
        printf("Waiting for a new incoming connection\n");
        SOCKET client_socket = accept(listen_socket, NULL, NULL);
        if (client_socket == INVALID_SOCKET) {
            fprintf(stderr, "accept\tError: %d\n", WSAGetLastError());
            break;
        }

        /*
         * The association must happen before the first WSARecv, otherwise
         * its completion would not reach this port.
         */
        if (CreateIoCompletionPort((HANDLE)client_socket, iocp, (ULONG_PTR)client_socket, 0) ==
            NULL) {
            fprintf(stderr, "CreateIoCompletionPort\tError: %lu\n", GetLastError());
            closesocket(client_socket);
            continue;
        }

        printf("Accepting new incoming connection, client socket fd: %llu\n",
               (unsigned long long)client_socket);
        post_recv(client_socket);
    }

    closesocket(listen_socket);
    CloseHandle(iocp);
    WSACleanup();
    return 1;
}
